"""Manual Windows experiment for isolated transparent illustration density.

Run with a local ACB2015 PDF and --output pointing outside source control.
The 800% case targets its illustration at page point (190, 1408).
No application defaults, native binaries or source PDFs are modified.
"""


def main():
    import ctypes,gc,json,os,statistics,time
    from pathlib import Path
    from unittest.mock import patch
    os.environ['QT_QPA_PLATFORM']='offscreen'
    import pymupdf
    from PyQt5.QtWidgets import QApplication
    from PyQt5.QtGui import QImage
    from pdfeditor.d2d_backend import D2DSurface
    from pdfeditor.reader_view import ReaderPageView
    from pdfeditor.gpu_raster import vector_page_from_pymupdf,VectorImage
    from tests.benchmark_gpu_pipeline import render_sample
    import argparse
    parser=argparse.ArgumentParser(description='Compare isolated transparent illustration source density; leaves product defaults unchanged.')
    parser.add_argument('pdf', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    args=parser.parse_args()
    app=QApplication([])
    user32=ctypes.WinDLL('user32',use_last_error=True)
    user32.CreateWindowExW.argtypes=[ctypes.c_uint32,ctypes.c_wchar_p,ctypes.c_wchar_p,ctypes.c_uint32,*([ctypes.c_int]*4),*([ctypes.c_void_p]*4)]
    user32.CreateWindowExW.restype=ctypes.c_void_p
    user32.DestroyWindow.argtypes=[ctypes.c_void_p]
    root=args.output;root.mkdir(parents=True,exist_ok=True);rows=[]
    width,height=1200,900

    def render(scene,page_size,transform,reps):
     hwnd=user32.CreateWindowExW(0,'STATIC','GPU check',0,0,0,width,height,None,None,None,None)
     view=ReaderPageView(use_opengl=False)
     surface=D2DSurface(hwnd,width,height)
     view._d2d_surface=surface;view._page_sizes={0:page_size}
     samples=[]
     try:
      view._native_vector_draws(0,scene);draws=view._d2d_vector_paths[0][1]
      for i in range(reps+2):
       retained=surface.create_scene(*page_size,draws)
       try:
        ms,_,_,pixels=render_sample(surface,retained,transform,width,height,'completed',.001)
        if i>=2:samples.append(ms)
       finally:retained.close()
      return pixels,statistics.median(samples)
     finally:
      view._release_d2d_surface();view.close();view.deleteLater();app.processEvents();user32.DestroyWindow(hwnd)


    with pymupdf.open(args.pdf) as doc:
     p=doc[0];r=p.rect
     for name,scale,cx,cy in [('fit',min(width/r.width,height/r.height),r.width/2,r.height/2),('800pct',8,190,1408)]:
      x,y=cx-width/scale/2,cy-height/scale/2
      region=None if name=='fit' else (x,y,x+width/scale,y+height/scale)
      transform=(scale,0,0,scale,-x*scale,-y*scale)
      bucket=max(1,scale)
      scenes={};outputs={};samples={k:[] for k in ('current','75pct','50pct')}
      for label,density in [('current',None),('75pct',.75),('50pct',.5)]:
       factor=2 if density is None else density*scale/bucket
       with patch('pdfeditor.gpu_regions.REGION_OVERSAMPLE',factor):
        start=time.perf_counter();scene=vector_page_from_pymupdf(p,bucket,viewport=region)
       assert scene.supported,scene.reason
       row=dict(case=name,variant=label,scale=scale,region_oversample=factor,prepare_ms=(time.perf_counter()-start)*1000,commands=len(scene.items),image_bytes=sum({id(i.pixels):len(i.pixels) for i in scene.items if isinstance(i,VectorImage)}.values()),illustration_bytes=sum(len(i.pixels) for i in scene.items if isinstance(i,VectorImage) and i.refresh_key is None))
       rows.append(row);scenes[label]=scene
      for cycle in range(3):
       labels=list(scenes)
       if cycle%2:labels.reverse()
       for label in labels:
        pixels,ms=render(scenes[label],(r.width,r.height),transform,5)
        samples[label].append(ms);outputs[label]=pixels
      for row in rows:
       if row['case']!=name:continue
       label=row['variant'];out=outputs[label];expected=outputs['current']
       differences=[abs(a-b) for a,b in zip(out,expected)]
       row.update(draw_median_ms=statistics.median(samples[label]),batch_medians_ms=samples[label],max_channel_delta=max(differences),mae=sum(differences)/len(differences),changed_pixels=sum(out[i:i+4]!=expected[i:i+4] for i in range(0,len(out),4)))
       QImage(out,width,height,width*4,QImage.Format_ARGB32_Premultiplied).save(str(root/f'{name}-{label}.png'))
       print(json.dumps(row),flush=True)
      (root/'results.json').write_text(json.dumps(rows,indent=2))
      del scenes,outputs;gc.collect();pymupdf.TOOLS.store_shrink(100)


if __name__ == "__main__":
    main()
