//! Windows SQLite cache; each worker owns one connection and every statement.
use super::{windows::Library,packet};
use std::{ffi::{c_void,c_char,CString},path::Path,ptr};
use std::os::windows::ffi::OsStrExt;
type Handle=*mut c_void;
type Destructor=Option<unsafe extern "C" fn(*mut c_void)>;
const CACHE_SCHEMA_VERSION:i64=1;
const MAX_MAPPED_BYTES:usize=256*1024*1024;
struct Api {
    open:unsafe extern "C" fn(*const c_void,*mut Handle)->i32,
    close:unsafe extern "C" fn(Handle)->i32,
    prepare:unsafe extern "C" fn(Handle,*const c_char,i32,*mut Handle,*mut *const c_char)->i32,
    finalize:unsafe extern "C" fn(Handle)->i32,
    step:unsafe extern "C" fn(Handle)->i32,
    bind_text:unsafe extern "C" fn(Handle,i32,*const c_char,i32,Destructor)->i32,
    bind_blob:unsafe extern "C" fn(Handle,i32,*const c_void,i32,Destructor)->i32,
    bind_int:unsafe extern "C" fn(Handle,i32,i64)->i32,
    column_blob:unsafe extern "C" fn(Handle,i32)->*const c_void,
    column_bytes:unsafe extern "C" fn(Handle,i32)->i32,
    column_int:unsafe extern "C" fn(Handle,i32)->i64,
    timeout:unsafe extern "C" fn(Handle,i32)->i32,
    _library:Library,
}
pub struct Cache {handle:Handle,api:Api,budget:usize}
struct Statement<'a>{cache:&'a Cache,handle:Handle}
impl Drop for Statement<'_>{fn drop(&mut self){unsafe{(self.cache.api.finalize)(self.handle);}}}
impl Drop for Cache{fn drop(&mut self){unsafe{(self.api.close)(self.handle);}}}
fn check(code:i32)->Result<(),String>{if code==0{Ok(())}else{Err(format!("SQLite operation failed ({code})"))}}
impl Cache {
    pub fn open(path:&Path,limit:usize,write:bool)->Result<Self,String>{
        if limit==0{return Err("cache disabled".into());}
        if write {
            if let Some(parent)=path.parent(){std::fs::create_dir_all(parent).map_err(|e|e.to_string())?;}
        } else if !path.is_file() { return Err("cache does not exist".into()); }
        let library=Library::load(Path::new("winsqlite3.dll"),true)?;
        let api=unsafe{Api{open:library.symbol(b"sqlite3_open16\0")?,close:library.symbol(b"sqlite3_close\0")?,
            prepare:library.symbol(b"sqlite3_prepare_v2\0")?,finalize:library.symbol(b"sqlite3_finalize\0")?,step:library.symbol(b"sqlite3_step\0")?,
            bind_text:library.symbol(b"sqlite3_bind_text\0")?,bind_blob:library.symbol(b"sqlite3_bind_blob\0")?,
            bind_int:library.symbol(b"sqlite3_bind_int64\0")?,
            column_blob:library.symbol(b"sqlite3_column_blob\0")?,column_bytes:library.symbol(b"sqlite3_column_bytes\0")?,column_int:library.symbol(b"sqlite3_column_int64\0")?,
            timeout:library.symbol(b"sqlite3_busy_timeout\0")?,_library:library}};
        let mut wide:Vec<u16>=path.as_os_str().encode_wide().collect();if wide.contains(&0){return Err("invalid cache path".into());}wide.push(0);
        let mut handle=ptr::null_mut();let code=unsafe{(api.open)(wide.as_ptr().cast(),&mut handle)};
        if code!=0{if !handle.is_null(){unsafe{(api.close)(handle);}}return Err("cache open failed".into());}
        let cache=Self{handle,api,budget:limit*9/10};unsafe{(cache.api.timeout)(handle,if write { 2000 } else { 0 });}
        if write {
            cache.exec("PRAGMA auto_vacuum=FULL")?;
            cache.exec(&format!("PRAGMA max_page_count={}",(limit/4096).max(4)))?;
        }
        cache.exec(&format!("PRAGMA mmap_size={}",limit.min(MAX_MAPPED_BYTES)))?;
        match cache.scalar("PRAGMA user_version")? {
            0 if write=>{
                cache.exec("CREATE TABLE IF NOT EXISTS scenes (key TEXT PRIMARY KEY, data BLOB, used REAL)")?;
                cache.exec("CREATE INDEX IF NOT EXISTS scenes_used ON scenes(used)")?;
                cache.exec(&format!("PRAGMA user_version={CACHE_SCHEMA_VERSION}"))?;
            },
            CACHE_SCHEMA_VERSION=>{},
            _=>return Err("unsupported GPU cache schema".into()),
        }
        Ok(cache)
    }
    fn prepare(&self,sql:&str)->Result<Statement<'_>,String>{
        let sql=CString::new(sql).map_err(|_|"invalid SQL")?;let mut handle=ptr::null_mut();
        let code=unsafe{(self.api.prepare)(self.handle,sql.as_ptr(),-1,&mut handle,ptr::null_mut())};
        if code!=0{if !handle.is_null(){unsafe{(self.api.finalize)(handle);}}return Err("cache statement failed".into());}
        Ok(Statement{cache:self,handle})
    }
    fn exec(&self,sql:&str)->Result<(),String>{
        let s=self.prepare(sql)?;loop{let code=unsafe{(self.api.step)(s.handle)};if code==101{return Ok(());}if code!=100{return Err(format!("cache write failed ({code})"));}}
    }
    fn scalar(&self,sql:&str)->Result<i64,String>{
        let s=self.prepare(sql)?;if unsafe{(self.api.step)(s.handle)}!=100{return Err("cache query failed".into());}Ok(unsafe{(self.api.column_int)(s.handle,0)})
    }
    fn key_exec(&self,sql:&str,key:&str)->Result<(),String>{
        let key=CString::new(key).map_err(|_|"invalid cache key")?;let s=self.prepare(sql)?;
        unsafe{check((self.api.bind_text)(s.handle,1,key.as_ptr(),-1,None))?;if (self.api.step)(s.handle)!=101{return Err("cache key write failed".into());}}Ok(())
    }
    pub fn load(&self,key:&str,scale:f64,keep_encoded:bool,password:Option<&str>)->Result<Option<(packet::Scene,Vec<u8>)>,String>{
        if key.len()>256{return Ok(None);}
        let max_blob = packet::LIMIT + 17000 + super::windows::ENC_CACHE_HEADER_LEN + 8;
        let blob={
            let key=CString::new(key).map_err(|_|"invalid cache key")?;
            let s=self.prepare(&format!("SELECT data FROM scenes WHERE key=? AND length(data)<={max_blob}"))?;
            unsafe{
                check((self.api.bind_text)(s.handle,1,key.as_ptr(),-1,None))?;
                if (self.api.step)(s.handle)!=100{return Ok(None);}
                let n=(self.api.column_bytes)(s.handle,0);let p=(self.api.column_blob)(s.handle,0);
                if n<=0||n as usize>max_blob||p.is_null(){return Ok(None);}
                std::slice::from_raw_parts(p.cast::<u8>(),n as usize).to_vec()
            }
        };
        // Release the SQLite reader before decrypting/decoding large scene blocks.
        let is_enc = blob.len() >= super::windows::ENC_CACHE_MAGIC.len()
            && &blob[..super::windows::ENC_CACHE_MAGIC.len()] == super::windows::ENC_CACHE_MAGIC;
        let plain = if let Some(pw) = password.filter(|s| !s.is_empty()) {
            if !is_enc { return Ok(None); }
            match super::windows::decrypt_cache_blob(key, pw, &blob) {
                Ok(dec) => dec,
                Err(_) => return Ok(None),
            }
        } else {
            if is_enc { return Ok(None); }
            blob
        };
        let scene=match packet::decode(&plain){Ok(scene) if scene.scale==scale=>scene,_=>return Ok(None)};
        // Contention while recording an access must not invalidate a good hit.
        let _=self.key_exec("UPDATE scenes SET used=julianday('now') WHERE key=?",key);
        Ok(Some((scene,if keep_encoded { plain } else { Vec::new() })))
    }
    pub fn save(&self,key:&str,data:&[u8],rebuild_ms:u64,doc_scope:&str,password:Option<&str>)->Result<(),String>{
        let encrypted;
        let stored: &[u8] = if let Some(pw) = password.filter(|s| !s.is_empty()) {
            encrypted = super::windows::encrypt_cache_blob(doc_scope, key, pw, data)?;
            &encrypted
        } else {
            data
        };
        let max_blob = packet::LIMIT + 17000 + super::windows::ENC_CACHE_HEADER_LEN + 8;
        if key.len()>256||stored.len()>self.budget||stored.len()>max_blob{return Ok(());}
        self.exec("BEGIN IMMEDIATE")?;
        let result=(||{
            // Keep the old scenes table and packet format readable by earlier
            // builds. Add a bounded recency bonus for costly small scenes.
            self.exec("CREATE TABLE IF NOT EXISTS scene_rebuild_cost (key TEXT PRIMARY KEY, ms INTEGER NOT NULL) WITHOUT ROWID")?;
            self.exec("CREATE TRIGGER IF NOT EXISTS scene_rebuild_delete AFTER DELETE ON scenes BEGIN DELETE FROM scene_rebuild_cost WHERE key=old.key; END")?;
            self.exec("CREATE VIEW IF NOT EXISTS scene_eviction AS SELECT scenes.key, length(data) AS size, used + min(coalesce(ms,0)*65536.0/max(length(data),65536),600)/86400.0 AS priority FROM scenes LEFT JOIN scene_rebuild_cost USING(key)")?;
            self.key_exec("DELETE FROM scenes WHERE key=?",key)?;
            let mut total=self.scalar("SELECT coalesce(sum(length(data)),0) FROM scenes")? as usize;
            while total+stored.len()>self.budget{
                let victim=self.scalar("SELECT size FROM scene_eviction ORDER BY priority,key LIMIT 1")? as usize;
                self.exec("DELETE FROM scenes WHERE key=(SELECT key FROM scene_eviction ORDER BY priority,key LIMIT 1)")?;
                total-=victim;
            }
            let key=CString::new(key).map_err(|_|"invalid cache key")?;
            let s=self.prepare("INSERT INTO scenes VALUES(?,?,julianday('now'))")?;
            unsafe{
                check((self.api.bind_text)(s.handle,1,key.as_ptr(),-1,None))?;
                check((self.api.bind_blob)(s.handle,2,stored.as_ptr().cast(),stored.len() as i32,None))?;
                if (self.api.step)(s.handle)!=101{return Err("cache insert failed".into());}
            }drop(s);
            let cost=self.prepare("INSERT OR REPLACE INTO scene_rebuild_cost VALUES(?,?)")?;
            unsafe {
                check((self.api.bind_text)(cost.handle,1,key.as_ptr(),-1,None))?;
                check((self.api.bind_int)(cost.handle,2,rebuild_ms.min(60_000) as i64))?;
                if (self.api.step)(cost.handle)!=101{return Err("cache cost write failed".into());}
            }
            drop(cost);self.exec("COMMIT")
        })();
        if result.is_err(){let _=self.exec("ROLLBACK");}result
    }
}
