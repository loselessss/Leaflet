//! Direct MuPDF event input, scope policy and resource normalization.
//! No Python scene objects, path tuples, glyph loops or region decisions.
use super::*;

struct Reader<'a>{data:&'a [u8],at:usize}
impl<'a> Reader<'a>{
    fn take(&mut self,n:usize)->CompileResult<&'a [u8]>{
        if n>self.data.len()-self.at{return Err(invalid("truncated native scene input"));}
        let p=&self.data[self.at..self.at+n];self.at+=n;Ok(p)
    }
    fn u32(&mut self)->CompileResult<u32>{Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))}
    fn u64(&mut self)->CompileResult<usize>{usize::try_from(u64::from_le_bytes(self.take(8)?.try_into().unwrap())).map_err(|_|invalid("native input overflow"))}
    fn number(&mut self)->CompileResult<f64>{let x=f64::from_le_bytes(self.take(8)?.try_into().unwrap());finite(&[x])?;Ok(x)}
    fn rect(&mut self)->CompileResult<Rect>{Ok([self.number()?,self.number()?,self.number()?,self.number()?])}
    fn matrix(&mut self)->CompileResult<Matrix>{Ok([self.number()?,self.number()?,self.number()?,self.number()?,self.number()?,self.number()?])}
    fn done(&self)->CompileResult<()>{if self.at!=self.data.len(){Err(invalid("trailing native input"))}else{Ok(())}}
}
struct Raw{kind:u32,flags:u32,area:Rect,alpha:f64,end:usize,capture:usize,density:f64,root:usize,backdrop_depth:usize}
fn intersect(a:Rect,b:Rect)->Rect {
    let x=a[0].max(b[0]);let y=a[1].max(b[1]);[x,y,a[2].min(b[2]).max(x),a[3].min(b[3]).max(y)]
}
fn area(r:Rect)->f64{(r[2]-r[0]).max(0.)*(r[3]-r[1]).max(0.)}
fn request(out:&mut Vec<u8>,mode:u32,start:usize,end:usize,rect:Rect,scale:f64){
    for x in [mode,start as u32,end as u32,0]{out.extend_from_slice(&x.to_le_bytes());}
    for x in rect.into_iter().chain([scale]){out.extend_from_slice(&x.to_le_bytes());}
}

pub fn plan(metadata:&[u8],page:Rect,scale:f64,viewport:Option<Rect>)->CompileResult<Vec<u8>>{
    finite(&page)?;if area(page)<=0.||!scale.is_finite()||scale<=0.||scale>64.{return Err(invalid("invalid native page scale"));}
    let view=viewport.unwrap_or(page);finite(&view)?;
    if view[2]<view[0]||view[3]<view[1]{return Err(invalid("invalid native viewport"));}
    if metadata.len()%48!=0||metadata.len()/48>COMMAND_LIMIT{return Err(invalid("invalid native metadata size"));}
    let build=||->CompileResult<Vec<u8>>{
        let mut reader=Reader{data:metadata,at:0};let mut raw:Vec<Raw>=Vec::new();let mut scopes:Vec<(u32,usize)>=Vec::new();
        while reader.at<metadata.len(){
            let kind=reader.u32()?;let flags=reader.u32()?;let area=reader.rect()?;let alpha=reader.number()?;
            if kind>21||!(0.0..=1.0).contains(&alpha){return Err(invalid("invalid native operation"));}
            let density=if matches!(kind,9..=11){
                ((flags&65535) as f64/(area[2]-area[0]).max(1e-9)).max((flags>>16) as f64/(area[3]-area[1]).max(1e-9))
            }else{64.};
            let i=raw.len();let root=scopes.iter().find(|(_,start)|matches!(raw[*start].kind,11|13|15|17)).map(|(_,s)|*s).unwrap_or(i);
            let backdrop_depth=scopes.iter().filter(|(_,s)|raw[*s].kind==15&&raw[*s].flags>>8!=0&&raw[*s].flags&1==0).count();
            raw.push(Raw{kind,flags,area,alpha,end:i,capture:i,density,root,backdrop_depth});
            match kind {
                2|3|6|7|11=>scopes.push((1,i)),13=>scopes.push((2,i)),15=>scopes.push((3,i)),17=>scopes.push((4,i)),
                14=>{let scope=scopes.last_mut().ok_or_else(||invalid("native mask underflow"))?;
                    if scope.0!=2{return Err(invalid("native crossed mask"));}raw[scope.1].capture=i;scope.0=1;},
                12|16|18=>{let expected=if kind==12{1}else if kind==16{3}else{4};
                    let (k,start)=scopes.pop().ok_or_else(||invalid("native scope underflow"))?;
                    if k!=expected{return Err(invalid("native crossed scope"));}raw[start].end=i;},_=>{}
            }
            if scopes.len()>DEPTH_LIMIT{return Err(invalid("native scope depth exceeded"));}
        }
        if !scopes.is_empty(){return Err(invalid("native unclosed scope"));}
        // Clip extents bound image allocation, including huge source images
        // exposed through a tiny Illustrator clipping path.
        let mut bounds=page;let mut stack=Vec::new();
        for r in &mut raw {
            match r.kind {
                2|3|6|7|11|13|15|17=>{stack.push(bounds);bounds=intersect(bounds,r.area);},
                12|16|18=>{bounds=stack.pop().ok_or_else(||invalid("native extent underflow"))?;},_=>{}
            }
            if matches!(r.kind,0..=11|13|15|17|21){r.area=intersect(r.area,bounds);}
        }
        // A zoomed, text-free crop with many overlapping ColorDodge groups
        // can be replayed once against its actual backdrop at display density.
        let crop=intersect(view,page);
        if viewport.is_some() && area(crop)>0. && area(crop)<area(page)*0.15
            && (crop[2]-crop[0])*scale<4096. && (crop[3]-crop[1])*scale<4096.
            && area(crop)*scale*scale<4_000_000. {
            let mut dodge_count=0;
            let mut has_text_or_tile=false;
            for r in &raw {
                if area(intersect(r.area,crop))<=0. {continue;}
                if matches!(r.kind,4..=7|17|21) {has_text_or_tile=true;break;}
                if r.kind==15 && r.flags>>8==6 {dodge_count+=1;}
            }
            if !has_text_or_tile && dodge_count>=8 {
                let mut out=Vec::new();
                request(&mut out,8,0,raw.len()-1,crop,scale);
                return Ok(out);
            }
        }
        // Extremely deep/large backdrop groups retain a bounded CPU escape.
        let mut local_captures=std::collections::BTreeMap::new();
        for (i,r) in raw.iter().enumerate(){
            if r.kind!=15{continue;}
            let dependent=r.flags>>8!=0&&r.flags&1==0&&r.flags&2==0;
            if dependent&&(r.backdrop_depth>=3||r.end-i>50000){local_captures.insert(r.root,raw[r.root].end);}
        }
        let mut jobs=Vec::new();let mut i=0;
        // The crop can discard paint well outside its bounds before asking
        // MuPDF to expand paths or glyphs. Retain a two-pixel margin for AA and
        // device-pixel hairlines, including degenerate stroke bounds.
        let cull_padding=2./scale;
        while i<raw.len(){
            let r=&raw[i];let mut mode=0;let mut end=i;let mut rect=intersect(intersect(r.area,page),view);
            // An offscreen mask clips away its complete content scope. Do not
            // emit a zero-sized GPU capture, or unbalance its closing clip.
            if matches!(r.kind,2|6|11|13)&&area(rect)<=0.{i=r.end+1;continue;}
            // Empty fills/images/shadings paint no ink. Strokes and stroke
            // clips deliberately stay live: zero-width hairlines are visible.
            if matches!(r.kind,0|8|9|10|21)&&area(rect)<=0.{i+=1;continue;}
            if viewport.is_some() && matches!(r.kind,1|4|5) && r.flags&0x80000000==0
                && (r.area[2]<view[0]-cull_padding||r.area[0]>view[2]+cull_padding
                    ||r.area[3]<view[1]-cull_padding||r.area[1]>view[3]+cull_padding) {
                i+=1;continue;
            }
            let mut density=(scale*if matches!(r.kind,9..=11){1.}else{2.}).min(64.).min(r.density.max(0.01));
            if let Some(last)=local_captures.get(&i){mode=7;end=*last;density=scale;}
            else {match r.kind {
                4=>{if r.flags&0x80000000!=0{mode=1;}},
                // Soft masks and stencil clipping execute on the GPU. Images
                // still decode into their original bounded sampling grid.
                8=>{if r.flags==0{mode=1;density=scale;}},9|10=>{mode=5;},
                17=>{mode=1;end=r.end;},

                _=>{}
            }}
            if mode!=0||r.kind==11{
                // Keep antialiased boundary pixels and round dimensions conservatively.
                if area(rect)>0.{let pad=1./density;rect=intersect([rect[0]-pad,rect[1]-pad,rect[2]+pad,rect[3]+pad],view);}
                let cap=(32*1024*1024/4) as f64;
                if area(rect)>0.{density=density.min((cap/area(rect)).sqrt()*0.98);
                    density=density.min(8190./(rect[2]-rect[0]).max(rect[3]-rect[1]));}
                if density<=0.||!density.is_finite(){return Err(invalid("native raster density exhausted"));}
            }
            jobs.push((mode,i,end,rect,density));i=end+1;
        }
        // Allocate the complete raster working set together, rather than letting
        // the first large image consume the budget reserved for later masks.
        let desired:f64=jobs.iter().filter(|j|j.0!=0||raw[j.1].kind==11).map(|j|{
            ((j.3[2]-j.3[0])*j.4+2.)*((j.3[3]-j.3[1])*j.4+2.)*5.
        }).sum();
        let factor=if desired>IMAGE_LIMIT as f64*0.9{(IMAGE_LIMIT as f64*0.9/desired).sqrt()}else{1.};
        let mut out=Vec::new();let mut total=0usize;
        for (mode,start,end,rect,density) in jobs{
            let sampled=mode!=0||raw[start].kind==11;
            let density=if sampled{density*factor}else{density};
            if sampled&&area(rect)>0.{
                let w=((rect[2]*density).ceil()-(rect[0]*density).floor()).max(0.);
                let h=((rect[3]*density).ceil()-(rect[1]*density).floor()).max(0.);
                total=total.checked_add((w*h*5.) as usize).ok_or_else(||invalid("native raster overflow"))?;
                if total>IMAGE_LIMIT{return Err(invalid("native raster resource budget exceeded"));}
            }
            request(&mut out,mode,start,end,rect,density);
        }
        Ok(out)
    };
    build()
}

fn argb(values:[f64;4])->u32{
    let c=values.map(|v|(v*255.).round_ties_even().clamp(0.,255.) as u32);
    (c[3]<<24)|(c[0]<<16)|(c[1]<<8)|c[2]
}
fn path_segment(path:&mut Vec<u8>,tag:u8,points:&[[f64;2]]){
    path.push(tag);for p in points{for value in p{path.extend_from_slice(&value.to_le_bytes());}}
}
fn polygon(points:&[[f64;2]])->Vec<u8>{
    let mut p=Vec::new();for (i,point) in points.iter().enumerate(){path_segment(&mut p,if i==0{1}else{2},&[*point]);}p.push(4);p
}
fn push(scene:&mut Scene,op:Operation,bounds:Option<Rect>,axis_clip:Option<Rect>){
    scene.commands.push(Command{op,matrix:IDENTITY,bounds,axis_clip,scope_end:None,capture_end:None,complex_depth:0,native_opcode:0});
}
fn gradient_input(p:&mut Reader<'_>,scene:&mut Scene,index:&mut HashMap<u64,Vec<u32>>)->CompileResult<()>{
    let kind=p.u32()?;let m=p.matrix()?;let b=p.rect()?;
    let coords=[p.number()?,p.number()?,p.number()?,p.number()?,p.number()?,p.number()?];
    let extend=[p.u32()?!=0,p.u32()?!=0];let mut lut=Vec::with_capacity(256);
    for _ in 0..256{lut.push(argb(p.rect()?));}p.done()?;
    if area(b)<=0.{return Ok(());}
    let point=|x:f64,y:f64|[x*m[0]+y*m[2]+m[4],x*m[1]+y*m[3]+m[5]];
    let stops=(0..=64).map(|i|{let t=i as f64/64.;(t,lut[(t*255.).round_ties_even() as usize])}).collect();
    let start=point(coords[0],coords[1]);let end=point(coords[3],coords[4]);
    let (path,radial)=if kind==2{
        let dx=end[0]-start[0];let dy=end[1]-start[1];let length=dx.hypot(dy);
        // MuPDF paints no ink for a truly zero-length axial shading. Do not
        // discard the rest of an otherwise usable page because of this no-op.
        if length==0.{return Ok(());}
        let u=[dx/length,dy/length];let v=[-u[1],u[0]];
        let corners=[[b[0],b[1]],[b[2],b[1]],[b[2],b[3]],[b[0],b[3]]];
        let t:Vec<_>=corners.iter().map(|p|((p[0]-start[0])*u[0]+(p[1]-start[1])*u[1])/length).collect();
        let mut lower=t.iter().copied().fold(f64::INFINITY,f64::min);let mut upper=t.iter().copied().fold(f64::NEG_INFINITY,f64::max);
        if !extend[0]{lower=lower.max(0.);}if !extend[1]{upper=upper.min(1.);}if upper<=lower{return Ok(());}
        let reach=(b[2]-b[0]).hypot(b[3]-b[1])+length+4.;
        let c0=[start[0]+u[0]*length*lower,start[1]+u[1]*length*lower];
        let c1=[start[0]+u[0]*length*upper,start[1]+u[1]*length*upper];
        (polygon(&[[c0[0]+v[0]*reach,c0[1]+v[1]*reach],[c1[0]+v[0]*reach,c1[1]+v[1]*reach],
                  [c1[0]-v[0]*reach,c1[1]-v[1]*reach],[c0[0]-v[0]*reach,c0[1]-v[1]*reach]]),None)
    }else if kind==3{
        let r=coords[5];if coords[2].abs()>1e-6||r<=1e-6{return Err(invalid("unsupported radial start radius"));}
        let c=end;let px=point(coords[3]+r,coords[4]);let py=point(coords[3],coords[4]+r);
        let x=[px[0]-c[0],px[1]-c[1]];let y=[py[0]-c[0],py[1]-c[1]];
        let at=|a:f64,b:f64|[c[0]+x[0]*a+y[0]*b,c[1]+x[1]*a+y[1]*b];
        let path = if extend[1] {
            // A clamped Direct2D brush already supplies the last stop outside
            // the ellipse. Keep the page/clip bounds instead of cutting it off.
            polygon(&[[b[0],b[1]],[b[2],b[1]],[b[2],b[3]],[b[0],b[3]]])
        } else {
            let k=0.5522847498307936;let mut path=Vec::new();path_segment(&mut path,1,&[at(1.,0.)]);
            for controls in [[at(1.,k),at(k,1.),at(0.,1.)],[at(-k,1.),at(-1.,k),at(-1.,0.)],
                             [at(-1.,-k),at(-k,-1.),at(0.,-1.)],[at(k,-1.),at(1.,-k),at(1.,0.)]]{
                path_segment(&mut path,3,&controls);
            }
            path.push(4);
            path
        };
        (path,Some([x[0].hypot(x[1]),y[0].hypot(y[1])]))
    }else{return Err(invalid("unknown native gradient"));};
    validate_path(&path)?;
    let clip=polygon(&[[b[0],b[1]],[b[2],b[1]],[b[2],b[3]],[b[0],b[3]]]);
    let clip=scene.intern(Resource::Path(clip),index)?;
    let resource=scene.intern(Resource::Path(path),index)?;
    push(scene,Operation::Clip{resource:clip,even_odd:false},Some(b),Some(b));
    let op=if let Some(radius)=radial{Operation::Radial{resource,center:end,origin:start,radius,stops,even_odd:false}}
        else{Operation::Linear{resource,start,end,stops,even_odd:false}};
    push(scene,op,Some(b),None);push(scene,Operation::ClipEnd,None,None);Ok(())
}
// The input adapter validates each path before it interns the bytes. Only
// independent fill/clip bounds are deferred. Scope analysis runs after joining.
struct PendingBounds { command:usize, resource:u32, matrix:Matrix, bounds:Option<Rect> }

// Owned path batches can be scheduled on the reader's persistent pool.
// Path storage moves out of the builder and returns before scope analysis.
pub struct NativeBoundsBatch {
    paths:std::sync::Arc<HashMap<u32,Vec<u8>>>,
    items:Vec<(usize,u32,Matrix)>,
}
pub struct NativeBoundsResult { bounds:Vec<(usize,Option<Rect>)> }
impl NativeBoundsBatch {
    pub fn run(self)->CompileResult<NativeBoundsResult>{
        let mut bounds=Vec::with_capacity(self.items.len());
        for (command,resource,matrix) in self.items {
            bounds.push((command,validated_path_bounds(&self.paths[&resource],matrix)?));
        }
        Ok(NativeBoundsResult{bounds})
    }
}
fn finish_bounds(scene:&mut Scene, pending:&mut [PendingBounds], workers:usize)->CompileResult<()> {
    if pending.is_empty() { return Ok(()); }
    let resources=&scene.resources;
    let calculate=|batch:&mut [PendingBounds]| -> CompileResult<()> {
        for item in batch {
            if let Resource::Path(bytes)=&resources[item.resource as usize] {
                item.bounds=validated_path_bounds(bytes,item.matrix)?;
            }
        }
        Ok(())
    };
    let count=workers.clamp(1,4).min(pending.len().div_ceil(256))
        .min(std::thread::available_parallelism().map_or(1,|n|n.get()));
    if count==1 {
        calculate(pending)?;
    } else {
        let size=pending.len().div_ceil(count);
        std::thread::scope(|scope| -> CompileResult<()> {
            let mut batches=pending.chunks_mut(size);
            let first=batches.next().unwrap();
            let mut handles=Vec::new();
            for batch in batches {
                let handle=std::thread::Builder::new().spawn_scoped(scope,move || calculate(batch))
                    .map_err(|_|invalid("cannot start path preparation thread"))?;
                handles.push(handle);
            }
            calculate(first)?;
            for handle in handles { handle.join().map_err(|_|invalid("path preparation failed"))??; }
            Ok(())
        })?;
    }
    for item in pending { scene.commands[item.command].bounds=item.bounds; }
    Ok(())
}

fn import_native(data:&[u8], workers:usize)->CompileResult<Scene>{
    let mut importer=NativeSceneBuilder::new(workers,false);
    importer.append(data)?;
    importer.finish_scene()
}

// Keep a run open across native result batches so its key matches the
// eventual scene analysis, without scanning any command more than once.
#[cfg(feature = "worker")]
#[derive(Default)]
pub struct StagedGeometryGroups {
    scanned: usize,
    pending: Option<(usize, (u32, bool))>,
    written: usize,
}

#[cfg(feature = "worker")]
impl StagedGeometryGroups {
    fn write_group(
        &mut self,
        commands: &[Command],
        even_odd: bool,
        remaining: &mut usize,
        output: &mut impl std::io::Write,
    ) -> std::io::Result<()> {
        let count = commands.len();
        if self.written >= 128 || !(8..=8192).contains(&count) || count * 256 > *remaining {
            return Ok(());
        }
        const ENTRY_BYTES: usize = 4 + 6 * 8;
        // The path stream uses width zero. Stride 1 identifies a geometry group.
        for value in [0u32, 0, u32::from(even_odd), 1, (count * ENTRY_BYTES) as u32] {
            output.write_all(&value.to_le_bytes())?;
        }
        for command in commands {
            let (resource, _, _) = command.instanced_fill().expect("instanced path run");
            output.write_all(&resource.to_le_bytes())?;
            for number in command.matrix {
                output.write_all(&number.to_le_bytes())?;
            }
        }
        self.written += 1;
        *remaining -= count * 256;
        Ok(())
    }
}

pub struct NativeSceneBuilder {
    scene: Scene,
    index: HashMap<u64,Vec<u32>>,
    pending: Vec<PendingBounds>,
    workers: usize,
    pack_images: bool,
    input_bytes: usize,
}

fn store_pixels(raw:Vec<u8>, enabled:bool)->Vec<u8> {
    if enabled && raw.len()>=32*1024 {
        let packed=lz4_flex::block::compress(&raw);
        if packed.len()<raw.len()*9/10 { return packed; }
    }
    raw
}

impl NativeSceneBuilder {
pub fn new(workers:usize, pack_images:bool)->Self {
    Self{scene:Scene::new(), index:HashMap::new(), pending:Vec::new(),
         workers, pack_images, input_bytes:0}
}
pub fn append(&mut self,data:&[u8])->CompileResult<()>{
    self.input_bytes=self.input_bytes.checked_add(data.len())
        .filter(|bytes|*bytes<=512*1024*1024)
        .ok_or_else(||invalid("native input byte budget exceeded"))?;
    // Each materialization batch is independent (including parallel lanes).
    let mut glyphs: Vec<u32> = Vec::new();
    let mut reader=Reader{data,at:0};
    let Self{scene,index,pending,workers,pack_images,..}=self;
    let workers=*workers;
    let pack_images=*pack_images;
    while reader.at<data.len(){
        if scene.commands.len()>=COMMAND_LIMIT{return Err(invalid("native output count exceeded"));}
        let kind=reader.u32()?;let len=reader.u64()?;let mut p=Reader{data:reader.take(len)?,at:0};
        let mut matrix=IDENTITY;let mut bounds=None;let mut axis_clip=None;
        let op=match kind{
            // Per-page ink transforms and palette, shared by all preparation lanes.
            28=>{
                if !(8+(83521+4913)*4..=4*1024*1024).contains(&len) ||
                    !p.data.starts_with(b"LFINKP01") || len%4!=0 {
                    return Err(invalid("invalid CMYK page palette"));
                }
                scene.intern(Resource::Profile(p.take(len)?.to_vec()),index)?;
                continue;
            },
            27=>{
                matrix=p.matrix()?;let width=p.u32()?;let height=p.u32()?;let interpolate=p.u32()?!=0;
                if width==0||height==0||width>8192||height>8192||width as u64*height as u64>8*1024*1024{return Err(invalid("invalid alpha image"));}
                let bytes=store_pixels(p.take(width as usize*height as usize)?.to_vec(),pack_images);
                let resource=scene.intern(Resource::Mask{bytes,width,height},index)?;
                Operation::Image{resource,opacity:1.,interpolate}
            },
            26=>{
                matrix=p.matrix()?;let opacity=p.number()?;let interpolate=p.u32()?&3!=0;
                let width=p.u32()?;let height=p.u32()?;let channels=p.u32()?;let intent=p.u32()?;
                let mw=p.u32()?;let mh=p.u32()?;let n=p.u64()?;
                if !(0.0..=1.0).contains(&opacity)||width==0||height==0||width>8192||height>8192||
                    width as u64*height as u64>8*1024*1024||!matches!(channels,3|4)||intent>3||n>4*1024*1024||
                    (n!=0&&n<128)||(channels==4&&n==0)||((mw==0)!=(mh==0))||mw>8192||mh>8192||mw as u64*mh as u64>8*1024*1024{
                    return Err(invalid("invalid native color image"));
                }
                let profile=if n!=0{Some(scene.intern(Resource::Profile(p.take(n)?.to_vec()),index)?)}else{None};
                let raw=p.take(width as usize*height as usize*channels as usize)?;
                let pixels=if channels==4{raw.to_vec()}else{
                    let mut rgba=Vec::with_capacity(width as usize*height as usize*4);
                    for rgb in raw.chunks_exact(3){rgba.extend_from_slice(rgb);rgba.push(255);}rgba
                };
                let mask=if mw!=0{Some(scene.intern(Resource::Mask{bytes:store_pixels(p.take(mw as usize*mh as usize)?.to_vec(),pack_images),width:mw,height:mh},index)?)}else{None};
                let resource=scene.intern(Resource::ColorImage{pixels:store_pixels(pixels,pack_images),width,height,channels,profile,mask,intent},index)?;
                Operation::Image{resource,opacity,interpolate}
            },
            25=>{
                matrix=p.matrix()?;let region=p.rect()?;let view=p.rect()?;let step=[p.number()?,p.number()?];let n=p.u64()?;
                if area(region)<=0.||area(view)<=0.||step[0]<view[2]-view[0]||step[1]<view[3]-view[1]||n>32*1024*1024{
                    return Err(invalid("invalid native pattern"));
                }
                let template=import_native(p.take(n)?,1)?;
                if template.resources.iter().any(|r|!matches!(r,Resource::Path(_)|Resource::Mesh(_)))||
                    template.commands.iter().any(|c|!matches!(c.op,Operation::Path{..}|Operation::Clip{..}|Operation::StrokeClip{..}|
                        Operation::Linear{..}|Operation::Radial{..}|Operation::ClipEnd|Operation::Mesh{..})){
                    return Err(invalid("unsafe native pattern program"));
                }
                let count=template.commands.len();let compiled=RustCompiledScene{scene:template.analyse()?,source_count:count};
                let resource=scene.intern(Resource::Pattern{packet:compiled.packet()?,view,step},index)?;
                Operation::Pattern{resource,area:region}
            },
            24=>{
                matrix=p.matrix()?;let width=p.u32()?;let height=p.u32()?;let target_width=p.u32()?;let target_height=p.u32()?;let n=p.u64()?;
                if width==0||height==0||width>8192||height>8192||width as u64*height as u64>16*1024*1024||n<4||n>32*1024*1024||
                    target_width==0||target_height==0||target_width>width||target_height>height{
                    return Err(invalid("invalid native JPEG"));
                }
                let bytes=p.take(n)?;
                if !bytes.starts_with(&[255,216]){return Err(invalid("invalid JPEG header"));}
                let resource=scene.intern(Resource::Jpeg{bytes:bytes.to_vec(),width,height,target_width,target_height},index)?;
                Operation::Image{resource,opacity:1.,interpolate:true}
            },
            8=>{gradient_input(&mut p,scene,index)?;continue;},
            0..=3=>{
                matrix=p.matrix()?;let even_odd=p.u32()?!=0;let encoding=p.u32()?;
                let groupable=encoding!=0;
                if encoding>2 || (encoding==2 && kind!=0) {
                    return Err(invalid("invalid glyph encoding"));
                }
                let color=argb(p.rect()?);let mut width=0.;let mut style=None;
                if kind==1||kind==3{
                    let mut start=p.u32()?;let dash=p.u32()?;let end=p.u32()?;let join=p.u32()?;
                    width=p.number()?;let miter=p.number()?;let mut phase=p.number()?;let n=p.u32()? as usize;
                    if n>4096||width<0.||miter<0.||start>3||dash>3||end>3||join>3{return Err(invalid("invalid native stroke"));}
                    let mut dashes=Vec::with_capacity(n);
                    for _ in 0..n{let v=p.number()?;if v<0.{return Err(invalid("negative native dash"));}dashes.push(v);}
                    if width==0.{start|=0x80000000;width=1.;}
                    if n>0{phase/=width;for v in &mut dashes{*v/=width;}}
                    style=Some(Stroke{start,dash,end,join,miter,phase,dashes});
                }
                let n=p.u64()?;
                let resource=if encoding==2 {
                    *glyphs.get(n).ok_or_else(||invalid("unknown glyph reference"))?
                } else {
                    let bytes=p.take(n)?;
                    validate_path(bytes)?;
                    if bytes.is_empty() && kind<2 {p.done()?;continue;}
                    if kind==2 {axis_clip=axis_rectangle(bytes,&matrix);}
                    let owned=if bytes.is_empty(){let mut v=vec![1];v.extend_from_slice(&[0;16]);v.push(4);v}else{bytes.to_vec()};
                    let id=scene.intern(Resource::Path(owned),index)?;
                    if kind==0 && groupable {glyphs.push(id);}
                    id
                };
                if kind==0 || (kind==2 && n!=0) {
                    let Resource::Path(bytes)=&scene.resources[resource as usize] else {
                        return Err(invalid("expected path resource"));
                    };
                    if workers<=1 {
                        bounds=validated_path_bounds(bytes,matrix)?;
                    } else {
                        pending.push(PendingBounds{command:scene.commands.len(),resource,matrix,bounds:None});
                    }
                }
                match kind{
                    0|1=>Operation::Path{resource,fill:if kind==0{Some(color)}else{None},stroke:if kind==1{Some(color)}else{None},width,style,even_odd,groupable,shading:false,instanced:groupable},
                    2=>Operation::Clip{resource,even_odd},_=>Operation::StrokeClip{resource,width,style}
                }
            },
            9|23=>{
                matrix=p.matrix()?;let width=p.u32()?;let height=p.u32()?;let stride=p.u32()?;
                // Smooth continuous-tone images; retain nearest sampling for
                // binary/stencil art unless the PDF explicitly requests it.
                let flags=p.u32()?;let interpolate=flags&3!=0;
                scene.preparation|=flags&0x7f00;
                let size=(height as usize).checked_mul(stride as usize).ok_or_else(||invalid("native image overflow"))?;
                if width==0||height==0||stride as u64!=width as u64*4||size>IMAGE_LIMIT{return Err(invalid("invalid native image"));}
                let rgba=p.take(size)?;let mut pixels=rgba.to_vec();
                for px in pixels.chunks_exact_mut(4){px.swap(0,2);}
                let resource=scene.intern(Resource::Image{pixels:store_pixels(pixels,pack_images),width,height,stride},index)?;
                if kind==23{Operation::BackdropImage{resource,interpolate}}
                else{Operation::Image{resource,opacity:1.,interpolate}}
            },
            12=>Operation::ClipEnd,
            13=>Operation::Mask{area:p.rect()?,luminosity:p.u32()?!=0,background:p.u32()?},
            14=>{let n=p.u32()? as usize;if n>65536{return Err(invalid("mask transfer budget"));}
                let transfer=(0..n).map(|_|p.number()).collect::<CompileResult<Vec<_>>>()?;Operation::MaskEnd{transfer}},
            21=>{let n=p.u64()?;if n>32*1024*1024||n%72!=0{return Err(invalid("invalid triangle mesh"));}
                let bytes=p.take(n)?;for value in bytes.chunks_exact(4){if !f32::from_le_bytes(value.try_into().unwrap()).is_finite(){return Err(invalid("nonfinite mesh"));}}
                let resource=scene.intern(Resource::Mesh(bytes.to_vec()),index)?;Operation::Mesh{resource}},
            15=>{let opacity=p.number()?;let flags=p.u32()?;let blend=flags&255;let mut isolated=p.u32()?!=0;let knockout=p.u32()?!=0;
                if flags&256!=0{scene.preparation|=0x8000;}
                if !(0.0..=1.0).contains(&opacity)||blend>15{return Err(invalid("invalid native group"));}
                // Single-ink blend sources can be isolated; normal knockout
                // groups retain the existing accepted isolation approximation.
                if knockout{isolated=true;}
                Operation::Group{opacity,blend,isolated,knockout}},
            16=>Operation::GroupEnd,_=>return Err(invalid("unknown materialized operation"))
        };
        p.done()?;scene.commands.push(Command{op,matrix,bounds,axis_clip,scope_end:None,capture_end:None,complex_depth:0,native_opcode:0});
    }
    Ok(())
}
#[cfg(feature="worker")]
pub fn stage_resources(&self, resource_cursor:&mut usize, command_cursor:&mut usize,
    seen_paths:&mut std::collections::HashSet<(u32,bool)>, remaining:&mut usize,
    output:&mut impl std::io::Write)->std::io::Result<()>{
    for (id,resource) in self.scene.resources.iter().enumerate().skip(*resource_cursor) {
        let Resource::Image{pixels,width,height,stride}=resource else{continue;};
        let raw_bytes=(*height as usize).saturating_mul(*stride as usize);
        if raw_bytes<8192 || raw_bytes>*remaining {continue;}
        *remaining-=raw_bytes;
        for value in [id as u32,*width,*height,*stride,pixels.len() as u32]{
            output.write_all(&value.to_le_bytes())?;
        }
        output.write_all(pixels)?;
    }
    *resource_cursor=self.scene.resources.len();
    for command in self.scene.commands.iter().skip(*command_cursor){
        let (id,even)=match command.op {
            Operation::Path{resource,even_odd,..} | Operation::Linear{resource,even_odd,..}
            | Operation::Radial{resource,even_odd,..} => (resource,even_odd),
            Operation::Clip{resource,even_odd} if command.axis_clip.is_none() => (resource,even_odd),
            Operation::StrokeClip{resource,..} => (resource,false),
            _=>continue,
        };
        let Resource::Path(data)=&self.scene.resources[id as usize] else{continue;};
        if data.len()>*remaining/4 || seen_paths.len()>=4096 || !seen_paths.insert((id,even)){continue;}
        *remaining-=data.len()*4;
        for value in [id,0,u32::from(even),0,data.len() as u32]{
            output.write_all(&value.to_le_bytes())?;
        }
        output.write_all(data)?;
    }
    *command_cursor=self.scene.commands.len();
    output.flush()
}
#[cfg(feature = "worker")]
pub fn stage_groups(
    &self,
    stage: &mut StagedGeometryGroups,
    completed: bool,
    remaining: &mut usize,
    output: &mut impl std::io::Write,
) -> std::io::Result<()> {
    let commands = &self.scene.commands;
    while stage.scanned < commands.len() {
        let index = stage.scanned;
        stage.scanned += 1;
        let style = commands[index].instanced_fill().map(|(_, fill, even)| (fill, even));
        if stage.pending.is_some_and(|(_, previous)| Some(previous) == style) {
            continue;
        }
        if let Some((first, (_, even))) = stage.pending.take() {
            stage.write_group(&commands[first..index], even, remaining, output)?;
        }
        stage.pending = style.map(|style| (index, style));
    }
    if completed {
        if let Some((first, (_, even))) = stage.pending.take() {
            stage.write_group(&commands[first..], even, remaining, output)?;
        }
    }
    output.flush()
}
fn finish_scene(mut self)->CompileResult<Scene>{
    finish_bounds(&mut self.scene,&mut self.pending,self.workers)?;
    Ok(self.scene)
}
pub fn finish_scheduled(
    mut self,workers:usize,
    schedule:impl FnOnce(Vec<NativeBoundsBatch>)->CompileResult<Vec<NativeBoundsResult>>,
)->CompileResult<RustCompiledScene>{
    if !self.pending.is_empty(){
        let mut paths=HashMap::new();
        for item in &self.pending {
            if !paths.contains_key(&item.resource){
                if let Resource::Path(bytes)=&mut self.scene.resources[item.resource as usize]{
                    paths.insert(item.resource,std::mem::take(bytes));
                }
            }
        }
        let paths=std::sync::Arc::new(paths);
        let count=workers.clamp(1,4).min(self.pending.len().div_ceil(256)).max(1);
        let size=self.pending.len().div_ceil(count);
        let batches=self.pending.chunks(size).map(|items|NativeBoundsBatch{
            paths:std::sync::Arc::clone(&paths),
            items:items.iter().map(|item|(item.command,item.resource,item.matrix)).collect(),
        }).collect();
        let results=schedule(batches)?;
        for result in results {
            for (command,bounds) in result.bounds {self.scene.commands[command].bounds=bounds;}
        }
        let paths=std::sync::Arc::try_unwrap(paths).map_err(|_|invalid("path preparation still owns resources"))?;
        for (resource,bytes) in paths {self.scene.resources[resource as usize]=Resource::Path(bytes);}
        self.pending.clear();
    }
    self.finish()
}
pub fn finish(self)->CompileResult<RustCompiledScene>{
    let owned=self.finish_scene()?;
    let source_count=owned.commands.len();
    let scene=owned.analyse()?;
    Ok(RustCompiledScene{scene,source_count})
}
}
pub fn compile(data:&[u8])->CompileResult<RustCompiledScene>{
    compile_with_workers(data,1)
}
pub fn compile_with_workers(data:&[u8], workers:usize)->CompileResult<RustCompiledScene>{
    let owned=import_native(data,workers)?;let source_count=owned.commands.len();
    let scene=owned.analyse()?;Ok(RustCompiledScene{scene,source_count})
}
#[cfg(feature="python")]
#[pyfunction]
#[pyo3(signature=(metadata,page,scale=1.,viewport=None))]
pub fn plan_native_scene<'py>(py:Python<'py>,metadata:&[u8],page:Rect,scale:f64,viewport:Option<Rect>)->CompileResult<Bound<'py,PyBytes>>{
    let bytes=py.detach(||plan(metadata,page,scale,viewport))?;Ok(PyBytes::new(py,&bytes))
}
#[cfg(feature="python")]
#[pyfunction]
#[pyo3(signature=(data,workers=1))]
pub fn compile_native_scene(py:Python<'_>,data:&[u8],workers:usize)->CompileResult<RustCompiledScene>{
    py.detach(||compile_with_workers(data,workers))
}
