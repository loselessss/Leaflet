//! Standalone reader worker. No interpreter, Qt, or Python ABI dependency.
#[cfg(all(feature="python",feature="worker"))]
compile_error!("Build worker with --no-default-features --features worker");
#[cfg(windows)] #[path="worker/windows.rs"] mod windows;
#[cfg(windows)] #[path="worker/packet.rs"] mod packet;
#[cfg(windows)] #[path="worker/cache.rs"] mod cache;
#[cfg(windows)] #[path="worker/orchestrator.rs"] mod orchestrator;
#[cfg(windows)] #[path="worker/service.rs"] mod service;
#[cfg(windows)]
use std::{path::PathBuf,sync::{atomic::AtomicBool,Arc},time::Instant,io::Write};

#[cfg(windows)]
struct Args{input:PathBuf,output:PathBuf,bridge:PathBuf,sdk:PathBuf,version:String,page:i32,scale:f64,timeout:f64,
    viewport:Option<[f64;4]>,cache:Option<PathBuf>,key:Option<String>,budget:usize,workers:usize,prepare_workers:usize,pack_images:bool,priority:u8,cancel:Option<PathBuf>,trace_lanes:Option<PathBuf>,stream_resources:bool,
    password:Option<String>,memory_only:bool,cancel_flag:Option<Arc<AtomicBool>>}
#[cfg(windows)]
impl Args{
    fn parse()->Result<Self,String>{
        Self::parse_words(std::env::args().skip(1).collect())
    }
    fn parse_words(words:Vec<String>)->Result<Self,String>{
        if words.iter().any(|s|s=="--help"){return Err("Leaflet GPU scene worker: INPUT RESULT --bridge DLL --mupdf DLL --expected-mupdf VERSION [--page N --scale S --timeout T --viewport x0 y0 x1 y1 --cache-db DB --cache-limit BYTES --disk-cache-key KEY]".into());}
        let mut a=Self{input:PathBuf::new(),output:PathBuf::new(),bridge:PathBuf::new(),sdk:PathBuf::new(),version:String::new(),
            page:0,scale:1.,timeout:10.,viewport:None,cache:None,key:None,budget:0,workers:2,prepare_workers:std::env::var("LEAFLET_PREPARE_WORKERS").ok().and_then(|s|s.parse().ok()).filter(|n|(1..=8).contains(n)).unwrap_or_else(||(std::thread::available_parallelism().map_or(1,|n|n.get())/2).clamp(1,8)),pack_images:false,priority:0,cancel:None,trace_lanes:None,stream_resources:false,
            password:None,memory_only:false,cancel_flag:None};
        let mut i=0;let mut positional=0;
        while i<words.len(){let name=&words[i];i+=1;
            if !name.starts_with("--"){match positional{0=>a.input=PathBuf::from(name),1=>a.output=PathBuf::from(name),_=>return Err("too many worker paths".into())}positional+=1;continue;}
            if name=="--stream-resources"{a.stream_resources=true;continue;}
            if name=="--background"{a.priority=1;continue;}
            if name=="--aggressive-band-merge"{continue;}
            if name=="--pack-images"{a.pack_images=true;continue;}
            let value=words.get(i).ok_or("missing worker option")?;i+=1;
            match name.as_str(){
                "--bridge"=>a.bridge=PathBuf::from(value),"--mupdf"=>a.sdk=PathBuf::from(value),"--expected-mupdf"=>a.version=value.clone(),
                "--page"=>a.page=value.parse().map_err(|_|"invalid page")?,"--scale"=>a.scale=value.parse().map_err(|_|"invalid scale")?,
                "--timeout"=>a.timeout=value.parse().map_err(|_|"invalid timeout")?,"--cache-db"=>a.cache=Some(PathBuf::from(value)),
                "--cache-limit"=>a.budget=value.parse().map_err(|_|"invalid cache budget")?,"--disk-cache-key"=>a.key=Some(value.clone()),
                "--prepare-workers"=>a.prepare_workers=value.parse().map_err(|_|"invalid preparation workers")?,
                "--transfer-workers"=>a.workers=value.parse().map_err(|_|"invalid transfer workers")?,"--base-scene"=>{},
                "--viewport"=>{let values=[value,words.get(i).ok_or("incomplete viewport")?,words.get(i+1).ok_or("incomplete viewport")?,words.get(i+2).ok_or("incomplete viewport")?];
                    let mut r=[0.;4];for (to,from) in r.iter_mut().zip(values){*to=from.parse::<f64>().map_err(|_|"invalid viewport")?;}i+=3;a.viewport=Some(r);},
                _=>return Err("unknown worker option".into())
            }
        }
        if positional!=2||a.bridge.as_os_str().is_empty()||a.sdk.as_os_str().is_empty()||a.version.is_empty()||a.page<0||!a.scale.is_finite()
            ||a.scale<1.||a.scale>64.||!a.timeout.is_finite()||a.timeout<0.||a.timeout>3600.||!(1..=8).contains(&a.prepare_workers)||a.workers>4||a.budget>16*1024*1024*1024{
            return Err("invalid worker request".into());}
        if let Some(r)=a.viewport{if r.iter().any(|v|!v.is_finite())||r[2]<=r[0]||r[3]<=r[1]{return Err("invalid worker viewport".into());}}
        Ok(a)
    }
}
#[cfg(windows)]
struct SceneOutput {
    payload: Vec<u8>,
    viewport: Option<[f64; 4]>,
    scratch: Option<ScratchWrite>,
}

#[cfg(windows)]
struct ScratchWrite {
    raw_scene: Option<packet::Scene>,
    rebuild_ms: u64,
}

#[cfg(windows)]
fn compile(a:&Args,start:Instant)->Result<SceneOutput,String>{
    let has_user_pw = a.password.as_deref().is_some_and(|p| !p.is_empty());
    let allow_cache = !a.memory_only || has_user_pw;
    let use_scratch = allow_cache && a.viewport.is_none() && a.key.is_some() && a.cache.is_some() && a.budget > 0;
    let cache = a.cache.as_ref().filter(|_| use_scratch)
        .and_then(|path| cache::Cache::open(path, a.budget, false).ok());
    if let (Some(cache),Some(key))=(&cache,&a.key){if let Ok(Some((scene,encoded)))=cache.load(key,a.scale,a.workers!=0,a.password.as_deref()){
        let direct = scene.commands <= 2_048 && scene.packet.len() <= 4 * 1024 * 1024
            && !scene.features.iter().any(|name| matches!(name.as_str(),
                "gpu-mask" | "gpu-backdrop" | "rgb-transparency-approximation" | "cpu-island"));
        orchestrator::report_first_frame_route(a, direct);
        let payload = if a.workers == 0 { packet::encode(&scene, 0)? } else { encoded };
        return Ok(SceneOutput { payload, viewport: None, scratch: None });
    }}
    let compile_started = Instant::now();
    if start.elapsed().as_secs_f64()>=a.timeout{return Err("GPU scene time budget exceeded".into());}
    let native=windows::Native::load(&a.bridge,&a.sdk,&a.version)?;
    orchestrator::prepare_default_color(&native,a);
    let mut viewport=a.viewport;
    use _path_packer::scene_compiler::native_input::{self,NativeSceneBuilder};
    let compiled={
        let mut job=native.open(&a.input,a.password.as_deref(),a.page,(a.timeout-start.elapsed().as_secs_f64()).max(0.))?;
        viewport=viewport.map(|r|[r[0].max(job.area[0]),r[1].max(job.area[1]),r[2].min(job.area[2]),r[3].min(job.area[3])]);
        if viewport.is_some_and(|r|r[2]<=r[0]||r[3]<=r[1]){return Err("invalid worker viewport".into());}
        let metadata = job.metadata()?;
        let plan = native_input::plan(metadata, job.area, a.scale, viewport)?;
        let estimate=orchestrator::estimate_scene(&plan, metadata);
        orchestrator::report_first_frame_route(a,estimate.direct);
        if job.can_clone() {
            orchestrator::compile(a,start,job,plan,estimate)?
        } else if a.pack_images {
            let mut builder=NativeSceneBuilder::new(estimate.bounds_workers(a.prepare_workers),true);
            // A raster request alone may contain a large image. Process it
            // separately so its raw output never accumulates with other images.
            const REQUEST_BYTES:usize=56;
            let mut first=0;
            for (index,request) in plan.chunks_exact(REQUEST_BYTES).enumerate() {
                let offset=index*REQUEST_BYTES;
                let mode=u32::from_le_bytes(request[..4].try_into().unwrap());
                let record=u32::from_le_bytes(request[4..8].try_into().unwrap()) as usize;
                let metadata=job.metadata()?;
                let kind=u32::from_le_bytes(metadata[record*48..record*48+4].try_into().unwrap());
                if mode!=0 || kind==11 {
                    if first<offset { builder.append(job.materialize(&plan[first..offset])?.bytes()?)?; }
                    first=offset+REQUEST_BYTES;
                    builder.append(job.materialize(&plan[offset..first])?.bytes()?)?;
                }
            }
            if first<plan.len() { builder.append(job.materialize(&plan[first..])?.bytes()?)?; }
            drop(job);
            builder.finish()?
        } else {
            let data=job.materialize(&plan)?;
            drop(job);
            native_input::compile_with_workers(data.bytes()?,estimate.bounds_workers(a.prepare_workers))?
        }
    };
    let mut features=compiled.feature_names();
    if a.viewport.is_some(){features.push("viewport-images".into());}
    let scene=packet::Scene{scale:a.scale,commands:compiled.commands_len() as u32,features,packet:compiled.packet()?};drop(compiled);
    if start.elapsed().as_secs_f64()>=a.timeout{return Err("GPU scene time budget exceeded".into());}
    let rebuild_ms = compile_started.elapsed().as_millis() as u64;
    let payload = packet::encode(&scene, a.workers)?;
    let scratch = use_scratch.then(|| ScratchWrite {
        raw_scene: (a.workers == 0).then_some(scene), rebuild_ms });
    Ok(SceneOutput { payload, viewport, scratch })
}
#[cfg(windows)]
fn doc_cache_scope(path:&PathBuf)->String{
    let meta = std::fs::metadata(path).ok();
    let size = meta.as_ref().map_or(0, |m| m.len());
    let mtime = meta.and_then(|m| m.modified().ok())
        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
        .map_or(0, |d| d.as_millis());
    format!("{}|{}|{}", path.to_string_lossy().to_lowercase(), size, mtime)
}
#[cfg(windows)]
fn save_scratch(a:&Args, write:ScratchWrite, payload:&[u8]){
    let has_user_pw = a.password.as_deref().is_some_and(|p| !p.is_empty());
    if a.memory_only && !has_user_pw { return; }
    if let (Some(key), Some(path)) = (&a.key, &a.cache) {
        let data = match write.raw_scene {
            Some(scene) => packet::encode(&scene, 2),
            None => Ok(payload.to_vec()),
        };
        if let Ok(data) = data {
            if let Ok(cache) = cache::Cache::open(path, a.budget, true) {
                let scope = doc_cache_scope(&a.input);
                let _ = cache.save(key, &data, write.rebuild_ms, &scope, a.password.as_deref());
            }
        }
    }
}
#[cfg(windows)]
pub(crate) fn run_pipe(a:&Args, ready:impl FnOnce(u32, Vec<u8>)){
    use std::sync::atomic::Ordering;
    if a.cancel_flag.as_ref().is_some_and(|f| f.load(Ordering::Acquire)) {
        ready(2, Vec::new());
        return;
    }
    let started = Instant::now();
    let (output, error, cancelled) = match compile(a, started) {
        Ok(output) => (output, false, false),
        Err(message) => {
            if a.cancel_flag.as_ref().is_some_and(|f| f.load(Ordering::Acquire))
                || message.contains("cancelled")
            {
                (SceneOutput { payload: Vec::new(), viewport: a.viewport, scratch: None }, false, true)
            } else {
                let reason = if started.elapsed().as_secs_f64() >= a.timeout
                    || message.contains("GPU scene time budget exceeded")
                {
                    "GPU scene time budget exceeded".to_string()
                } else {
                    format!("unsupported Rust GPU scene: {message}")
                };
                let payload = reason.chars().take(1024).collect::<String>().into_bytes();
                (SceneOutput { payload, viewport: a.viewport, scratch: None }, true, false)
            }
        }
    };
    if cancelled {
        ready(2, Vec::new());
        return;
    }
    let mut frame = Vec::with_capacity(64 + output.payload.len());
    frame.extend_from_slice(&packet::result_header(a.scale, output.viewport, error, output.payload.len()));
    frame.extend_from_slice(&output.payload);
    // Flush the encrypted/decrypted result to the reader before SQLite write.
    ready(if error { 1 } else { 0 }, frame);
    if let Some(write) = output.scratch {
        save_scratch(a, write, &output.payload);
    }
}
#[cfg(windows)]
fn run(a:&Args,ready:impl FnOnce())->Result<(),String>{
    let started=Instant::now();
    let (output,error)=match compile(a,started){Ok(output)=>(output,false),Err(message)=>{
        let reason=if started.elapsed().as_secs_f64()>=a.timeout||message.contains("GPU scene time budget exceeded"){"GPU scene time budget exceeded".to_string()}
            else{format!("unsupported Rust GPU scene: {message}")};
        let payload=reason.chars().take(1024).collect::<String>().into_bytes();
        (SceneOutput { payload, viewport: a.viewport, scratch: None },true)
    }};
    let mut temporary=a.output.as_os_str().to_os_string();temporary.push(".tmp");let temporary=PathBuf::from(temporary);
    let result=(||{
        let mut file=std::fs::File::create(&temporary).map_err(|e|e.to_string())?;
        file.write_all(&packet::result_header(a.scale,output.viewport,error,output.payload.len())).map_err(|e|e.to_string())?;
        file.write_all(&output.payload).map_err(|e|e.to_string())?;file.flush().map_err(|e|e.to_string())?;drop(file);
        std::fs::rename(&temporary,&a.output).map_err(|e|e.to_string())
    })();
    if result.is_err(){let _=std::fs::remove_file(temporary);}
    result?;
    // The render can consume the atomic result before scratch compression
    // and SQLite eviction. The worker still holds its existing capacity slot.
    ready();
    if let Some(write) = output.scratch {
        save_scratch(a, write, &output.payload);
    }
    Ok(())
}
fn main(){
    #[cfg(windows)]{
        let words:Vec<_>=std::env::args().skip(1).collect();
        if words.first().is_some_and(|s|s=="--service"){
            let result=(||{
                let directory=words.get(1).ok_or("missing service directory")?;
                let parent=words.get(2).ok_or("missing service parent")?.parse::<u32>().map_err(|_|"invalid parent")?;
                service::serve(PathBuf::from(directory),parent)
            })();
            if let Err(error)=result{eprintln!("{error}");std::process::exit(1);}
            return;
        }
        if words.first().is_some_and(|s|s=="--pipe-service"){
            let result=(||{
                let parent=words.get(1).ok_or("missing service parent")?.parse::<u32>().map_err(|_|"invalid parent")?;
                service::serve_pipe(parent)
            })();
            if let Err(error)=result{eprintln!("{error}");std::process::exit(1);}
            return;
        }
        match Args::parse().and_then(|a|run(&a,||{})){Ok(())=>{},Err(e)=>{eprintln!("{e}");std::process::exit(1);}}}
    #[cfg(not(windows))]{eprintln!("Windows native worker required");std::process::exit(1);}
}
