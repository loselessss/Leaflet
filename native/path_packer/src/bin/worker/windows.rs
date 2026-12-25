//! The only unsafe boundary: owned DLLs, checked native buffers and Windows CNG.
use std::sync::{atomic::{AtomicBool,Ordering},Arc};
use std::{ffi::{c_void,c_char,CStr,CString},path::Path,ptr};
use std::os::windows::ffi::OsStrExt;
type Handle=*mut c_void;
#[link(name="kernel32")]
unsafe extern "system" {
    fn LoadLibraryExW(path:*const u16,file:Handle,flags:u32)->Handle;
    fn GetProcAddress(module:Handle,name:*const c_char)->*mut c_void;
    fn FreeLibrary(module:Handle)->i32;
}
pub struct Library(Handle);
impl Library {
    pub fn load(path:&Path,system:bool)->Result<Self,String>{
        let mut wide:Vec<u16>=path.as_os_str().encode_wide().collect();
        if wide.contains(&0){return Err("invalid library path".into());}wide.push(0);
        let handle=unsafe{LoadLibraryExW(wide.as_ptr(),ptr::null_mut(),if system{0x800}else{0x1100})};
        if handle.is_null(){return Err(format!("native library unavailable: {}",std::io::Error::last_os_error()));}Ok(Self(handle))
    }
    pub unsafe fn symbol<T:Copy>(&self,name:&'static [u8])->Result<T,String>{
        let pointer=GetProcAddress(self.0,name.as_ptr().cast());
        if pointer.is_null()||std::mem::size_of::<T>()!=std::mem::size_of::<Handle>(){return Err("native entry point unavailable".into());}
        Ok(std::mem::transmute_copy(&pointer))
    }
}
impl Drop for Library{fn drop(&mut self){unsafe{FreeLibrary(self.0);}}}

type Open=unsafe extern "C" fn(*const c_char,i32,f64,*mut f64,*mut *const u8,*mut usize)->Handle;
type OpenWithPassword=unsafe extern "C" fn(*const c_char,*const c_char,i32,f64,*mut f64,*mut *const u8,*mut usize)->Handle;
type Materialize=unsafe extern "C" fn(Handle,*const u8,usize,*mut *const u8,*mut usize)->Handle;
type DropFn=unsafe extern "C" fn(Handle);
type WarmRasterColor=unsafe extern "C" fn(Handle,*const u8,usize);
type CloneLane=unsafe extern "C" fn(Handle)->Handle;
pub struct Native {
    clone_lane:Option<CloneLane>,
    warm_raster_color:Option<WarmRasterColor>,
    warm_default_raster_color:Option<unsafe extern "C" fn()>,
    default_color_scheduled:AtomicBool,
    open:Open,open_with_password:Option<OpenWithPassword>,materialize:Materialize,drop_job:DropFn,drop_buffer:DropFn,
    error:unsafe extern "C" fn()->*const c_char,
    _bridge:Library,_sdk:Library,
}
impl Native {
    pub fn load(bridge:&Path,sdk:&Path,version:&str)->Result<Arc<Self>,String>{
        type Key=(std::path::PathBuf,std::path::PathBuf,String);
        static CACHE:std::sync::OnceLock<std::sync::Mutex<std::collections::HashMap<Key,Arc<Native>>>>=std::sync::OnceLock::new();
        let key=(bridge.to_path_buf(),sdk.to_path_buf(),version.to_string());
        let mut cache=CACHE.get_or_init(Default::default).lock().map_err(|_|"native library cache poisoned")?;
        if let Some(native)=cache.get(&key){return Ok(Arc::clone(native));}
        let sdk=Library::load(sdk,false)?;let bridge=Library::load(bridge,false)?;
        unsafe{
            let abi:unsafe extern "C" fn()->u32=bridge.symbol(b"leaflet_scene_abi\0")?;
            let get_version:unsafe extern "C" fn()->*const c_char=bridge.symbol(b"leaflet_path_version\0")?;
            let actual_abi=abi();
            if actual_abi!=5{return Err(format!("native scene ABI mismatch (bridge={actual_abi}, worker=5)"));}
            let actual_version=CStr::from_ptr(get_version()).to_string_lossy();
            if actual_version!=version{return Err(format!("native MuPDF version mismatch (bridge={actual_version}, runtime={version})"));}
            let native=Arc::new(Self{
                warm_default_raster_color:bridge.symbol(b"leaflet_scene_warm_default_raster_color\0").ok(),
                default_color_scheduled:AtomicBool::new(false),
                warm_raster_color:bridge.symbol(b"leaflet_scene_warm_raster_color\0").ok(),clone_lane:bridge.symbol(b"leaflet_scene_clone_lane\0").ok(),open:bridge.symbol(b"leaflet_scene_open\0")?,open_with_password:bridge.symbol(b"leaflet_scene_open_with_password\0").ok(),materialize:bridge.symbol(b"leaflet_scene_materialize\0")?,
                drop_job:bridge.symbol(b"leaflet_scene_drop\0")?,drop_buffer:bridge.symbol(b"leaflet_path_drop\0")?,
                error:bridge.symbol(b"leaflet_scene_error\0")?,_bridge:bridge,_sdk:sdk});
            cache.insert(key,Arc::clone(&native));Ok(native)
        }
    }
    pub fn schedule_default_color(&self)->bool{
        self.warm_default_raster_color.is_some()
            && !self.default_color_scheduled.swap(true,Ordering::Relaxed)
    }
    pub fn warm_default_color(&self){
        if let Some(warm)=self.warm_default_raster_color{unsafe{warm();}}
    }
    fn message(&self)->String{unsafe{let p=(self.error)();if p.is_null(){"native PDF failure".into()}else{CStr::from_ptr(p).to_string_lossy().into_owned()}}}
    pub fn open(self:&Arc<Self>,path:&Path,password:Option<&str>,page:i32,timeout:f64)->Result<Job,String>{
        let path=CString::new(path.to_str().ok_or("invalid PDF path")?).map_err(|_|"invalid PDF path")?;
        let mut area=[0.;4];let mut data=ptr::null();let mut length=0;
        let handle=if let Some(pw)=password{
            let open_pw=self.open_with_password.ok_or("encrypted PDF bridge entry point unavailable")?;
            if pw.as_bytes().contains(&0){return Err("invalid PDF password".into());}
            let mut pw_buf=Vec::with_capacity(pw.len()+1);
            pw_buf.extend_from_slice(pw.as_bytes());
            pw_buf.push(0);
            let h=unsafe{(open_pw)(path.as_ptr(),pw_buf.as_ptr().cast(),page,timeout,area.as_mut_ptr(),&mut data,&mut length)};
            zero_bytes(&mut pw_buf);
            h
        }else{
            unsafe{(self.open)(path.as_ptr(),page,timeout,area.as_mut_ptr(),&mut data,&mut length)}
        };
        if handle.is_null(){return Err(self.message());}
        let job=Job{native:Arc::clone(self),handle,data,length,area,_captured_source:None};job.metadata()?;Ok(job)
    }
}
pub struct Job{native:Arc<Native>,handle:Handle,data:*const u8,length:usize,pub area:[f64;4],_captured_source:Option<CapturedJob>}
impl Job{
    pub fn metadata(&self)->Result<&[u8],String>{checked_bytes(self.data,self.length)}
    pub fn materialize(&mut self,requests:&[u8])->Result<Buffer,String>{
        // The bridge allocates a detached Result, released by Buffer::drop.
        let mut data=ptr::null();let mut length=0;
        let handle=unsafe{(self.native.materialize)(self.handle,requests.as_ptr(),requests.len(),&mut data,&mut length)};
        if handle.is_null(){return Err(self.native.message());}
        let buffer=Buffer{native:Arc::clone(&self.native),handle,data,length};buffer.bytes()?;Ok(buffer)
    }
}
impl Drop for Job{fn drop(&mut self){unsafe{(self.native.drop_job)(self.handle);}}}
pub struct Buffer{native:Arc<Native>,handle:Handle,data:*const u8,length:usize}
impl Buffer{pub fn bytes(&self)->Result<&[u8],String>{checked_bytes(self.data,self.length)}}
impl Drop for Buffer{fn drop(&mut self){unsafe{(self.native.drop_buffer)(self.handle);}}}
fn checked_bytes<'a>(data:*const u8,length:usize)->Result<&'a [u8],String>{
    if length>512*1024*1024||(length>0&&data.is_null()){return Err("native buffer budget exceeded".into());}
    if length==0{Ok(&[])}else{Ok(unsafe{std::slice::from_raw_parts(data,length)})}
}

#[link(name="bcrypt")]
unsafe extern "system" {
    fn BCryptOpenAlgorithmProvider(out:*mut Handle,name:*const u16,provider:*const u16,flags:u32)->i32;
    fn BCryptGetProperty(handle:Handle,name:*const u16,data:*mut u8,size:u32,written:*mut u32,flags:u32)->i32;
    fn BCryptSetProperty(handle:Handle,name:*const u16,input:*const u8,size:u32,flags:u32)->i32;
    fn BCryptCreateHash(algorithm:Handle,out:*mut Handle,object:*mut u8,size:u32,secret:*const u8,secret_size:u32,flags:u32)->i32;
    fn BCryptHashData(hash:Handle,data:*const u8,size:u32,flags:u32)->i32;
    fn BCryptFinishHash(hash:Handle,data:*mut u8,size:u32,flags:u32)->i32;
    fn BCryptDestroyHash(hash:Handle)->i32;
    fn BCryptCloseAlgorithmProvider(algorithm:Handle,flags:u32)->i32;
    fn BCryptGenRandom(algorithm:Handle,buf:*mut u8,len:u32,flags:u32)->i32;
    fn BCryptDeriveKeyPBKDF2(algorithm:Handle,password:*const u8,password_len:u32,salt:*const u8,salt_len:u32,iterations:u64,derived:*mut u8,derived_len:u32,flags:u32)->i32;
    fn BCryptGenerateSymmetricKey(algorithm:Handle,out:*mut Handle,object:*mut u8,object_len:u32,secret:*const u8,secret_len:u32,flags:u32)->i32;
    fn BCryptDestroyKey(key:Handle)->i32;
    fn BCryptEncrypt(key:Handle,input:*const u8,input_len:u32,padding:*mut c_void,iv:*mut u8,iv_len:u32,output:*mut u8,output_len:u32,result:*mut u32,flags:u32)->i32;
    fn BCryptDecrypt(key:Handle,input:*const u8,input_len:u32,padding:*mut c_void,iv:*mut u8,iv_len:u32,output:*mut u8,output_len:u32,result:*mut u32,flags:u32)->i32;
}
struct Algorithm(Handle);impl Drop for Algorithm{fn drop(&mut self){unsafe{BCryptCloseAlgorithmProvider(self.0,0);}}}
struct Hash(Handle);impl Drop for Hash{fn drop(&mut self){unsafe{BCryptDestroyHash(self.0);}}}
struct SymKey(Handle);impl Drop for SymKey{fn drop(&mut self){unsafe{BCryptDestroyKey(self.0);}}}
#[repr(C)]
struct BcryptAuthenticatedCipherModeInfo {
    cb_size:u32,
    dw_info_version:u32,
    pb_nonce:*mut u8,
    cb_nonce:u32,
    pb_auth_data:*mut u8,
    cb_auth_data:u32,
    pb_tag:*mut u8,
    cb_tag:u32,
    pb_mac_context:*mut u8,
    cb_mac_context:u32,
    cb_aad:u32,
    cb_data:u64,
    dw_flags:u32,
}
pub fn zero_bytes(buf:&mut [u8]){
    for b in buf{unsafe{ptr::write_volatile(b,0);}}
    std::sync::atomic::compiler_fence(std::sync::atomic::Ordering::SeqCst);
}
pub const ENC_CACHE_MAGIC:&[u8;8]=b"LFEC\x01\0\0\0";
pub const ENC_CACHE_HEADER_LEN:usize=56;
const ENC_CACHE_ITERATIONS:u32=100_000;
const BCRYPT_ALG_HANDLE_HMAC_FLAG:u32=0x0000_0008;
const BCRYPT_USE_SYSTEM_PREFERRED_RNG:u32=0x0000_0002;
const BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION:u32=1;
const MAX_CRYPTO_CACHE_ENTRIES:usize=32;

fn wide(s:&str)->Vec<u16>{s.encode_utf16().chain(Some(0)).collect()}
fn success(code:i32)->Result<(),String>{if code<0{Err(format!("native CNG failure (0x{:08X})",code as u32))}else{Ok(())}}
pub fn sha256(prefix:&[u8],data:&[u8])->Result<[u8;32],String>{
    unsafe{
        let mut algorithm=ptr::null_mut();success(BCryptOpenAlgorithmProvider(&mut algorithm,wide("SHA256").as_ptr(),ptr::null(),0))?;
        let algorithm=Algorithm(algorithm);let mut length=0u32;let mut written=0;
        success(BCryptGetProperty(algorithm.0,wide("ObjectLength").as_ptr(),(&mut length as *mut u32).cast(),4,&mut written,0))?;
        if length>1024*1024{return Err("invalid hash object size".into());}
        let mut object=vec![0u8;length as usize];let mut hash=ptr::null_mut();
        success(BCryptCreateHash(algorithm.0,&mut hash,object.as_mut_ptr(),length,ptr::null(),0,0))?;let hash=Hash(hash);
        for input in [prefix,data]{for block in input.chunks(64*1024*1024){success(BCryptHashData(hash.0,block.as_ptr(),block.len() as u32,0))?;}}
        let mut output=[0;32];success(BCryptFinishHash(hash.0,output.as_mut_ptr(),32,0))?;Ok(output)
    }
}
fn derive_key(salt:&[u8;16],password:&str,iterations:u32)->Result<[u8;32],String>{
    use std::collections::HashMap;
    use std::sync::{Mutex,OnceLock};
    type KeyId=([u8;16],[u8;32],u32);
    static KEYS:OnceLock<Mutex<HashMap<KeyId,[u8;32]>>>=OnceLock::new();
    let pw_fp=sha256(b"lfec-pw-fp",password.as_bytes())?;
    let id=(*salt,pw_fp,iterations);
    let cache=KEYS.get_or_init(Default::default);
    if let Some(key)=cache.lock().map_err(|_|"key cache poisoned")?.get(&id).copied(){
        return Ok(key);
    }
    let mut key=[0u8;32];
    unsafe{
        let mut alg=ptr::null_mut();
        success(BCryptOpenAlgorithmProvider(&mut alg,wide("SHA256").as_ptr(),ptr::null(),BCRYPT_ALG_HANDLE_HMAC_FLAG))?;
        let alg=Algorithm(alg);
        let pw_bytes=password.as_bytes();
        success(BCryptDeriveKeyPBKDF2(
            alg.0,
            pw_bytes.as_ptr(),pw_bytes.len() as u32,
            salt.as_ptr(),salt.len() as u32,
            iterations as u64,
            key.as_mut_ptr(),key.len() as u32,
            0,
        ))?;
    }
    let mut map=cache.lock().map_err(|_|"key cache poisoned")?;
    if map.len()>=MAX_CRYPTO_CACHE_ENTRIES{
        if let Some(first)=map.keys().next().copied(){
            if let Some(mut old)=map.remove(&first){zero_bytes(&mut old);}
        }
    }
    map.insert(id,key);
    Ok(key)
}
fn salt_for_document(doc_scope:&str,password:&str)->Result<[u8;16],String>{
    use std::collections::HashMap;
    use std::sync::{Mutex,OnceLock};
    type DocId=([u8;32],[u8;32]);
    static SALTS:OnceLock<Mutex<HashMap<DocId,[u8;16]>>>=OnceLock::new();
    let doc_fp=sha256(b"lfec-doc",doc_scope.as_bytes())?;
    let pw_fp=sha256(b"lfec-pw-fp",password.as_bytes())?;
    let id=(doc_fp,pw_fp);
    let cache=SALTS.get_or_init(Default::default);
    if let Some(salt)=cache.lock().map_err(|_|"salt cache poisoned")?.get(&id).copied(){
        return Ok(salt);
    }
    let mut salt=[0u8;16];
    success(unsafe{BCryptGenRandom(ptr::null_mut(),salt.as_mut_ptr(),salt.len() as u32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)})?;
    let mut map=cache.lock().map_err(|_|"salt cache poisoned")?;
    if map.len()>=MAX_CRYPTO_CACHE_ENTRIES{
        if let Some(first)=map.keys().next().copied(){map.remove(&first);}
    }
    map.insert(id,salt);
    Ok(salt)
}
fn open_aes_gcm()->Result<(Algorithm,Vec<u8>),String>{
    unsafe{
        let mut alg=ptr::null_mut();
        success(BCryptOpenAlgorithmProvider(&mut alg,wide("AES").as_ptr(),ptr::null(),0))?;
        let alg=Algorithm(alg);
        let gcm=wide("ChainingModeGCM");
        let gcm_bytes=std::slice::from_raw_parts(gcm.as_ptr().cast::<u8>(),gcm.len()*2);
        success(BCryptSetProperty(alg.0,wide("ChainingMode").as_ptr(),gcm_bytes.as_ptr(),gcm_bytes.len() as u32,0))?;
        let mut obj_len=0u32;let mut written=0u32;
        success(BCryptGetProperty(alg.0,wide("ObjectLength").as_ptr(),(&mut obj_len as *mut u32).cast(),4,&mut written,0))?;
        if obj_len==0||obj_len>1024*1024{return Err("invalid AES key object size".into());}
        Ok((alg,vec![0u8;obj_len as usize]))
    }
}
pub fn encrypt_cache_blob(doc_scope:&str,aad_key:&str,password:&str,plaintext:&[u8])->Result<Vec<u8>,String>{
    if password.is_empty(){return Err("empty cache encryption password".into());}
    if plaintext.len()>u32::MAX as usize{return Err("cache payload too large".into());}
    let salt=salt_for_document(doc_scope,password)?;
    let mut nonce=[0u8;12];
    success(unsafe{BCryptGenRandom(ptr::null_mut(),nonce.as_mut_ptr(),nonce.len() as u32,BCRYPT_USE_SYSTEM_PREFERRED_RNG)})?;
    let mut key_bytes=derive_key(&salt,password,ENC_CACHE_ITERATIONS)?;
    let mut out=vec![0u8;ENC_CACHE_HEADER_LEN+plaintext.len()];
    out[..8].copy_from_slice(ENC_CACHE_MAGIC);
    out[8..12].copy_from_slice(&ENC_CACHE_ITERATIONS.to_le_bytes());
    out[12..28].copy_from_slice(&salt);
    out[28..40].copy_from_slice(&nonce);
    let mut aad=Vec::with_capacity(40+aad_key.len());
    aad.extend_from_slice(&out[..40]);
    aad.extend_from_slice(aad_key.as_bytes());
    let mut tag=[0u8;16];
    let result=(||{
        let (alg,mut key_obj)=open_aes_gcm()?;
        let mut key_handle=ptr::null_mut();
        unsafe{
            success(BCryptGenerateSymmetricKey(alg.0,&mut key_handle,key_obj.as_mut_ptr(),key_obj.len() as u32,key_bytes.as_ptr(),key_bytes.len() as u32,0))?;
            let key=SymKey(key_handle);
            let mut info=BcryptAuthenticatedCipherModeInfo{
                cb_size:std::mem::size_of::<BcryptAuthenticatedCipherModeInfo>() as u32,
                dw_info_version:BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION,
                pb_nonce:nonce.as_mut_ptr(),
                cb_nonce:nonce.len() as u32,
                pb_auth_data:aad.as_mut_ptr(),
                cb_auth_data:aad.len() as u32,
                pb_tag:tag.as_mut_ptr(),
                cb_tag:tag.len() as u32,
                pb_mac_context:ptr::null_mut(),
                cb_mac_context:0,
                cb_aad:0,
                cb_data:0,
                dw_flags:0,
            };
            let mut written=0u32;
            let dst=if plaintext.is_empty(){ptr::null_mut()}else{out[ENC_CACHE_HEADER_LEN..].as_mut_ptr()};
            let src=if plaintext.is_empty(){ptr::null()}else{plaintext.as_ptr()};
            success(BCryptEncrypt(
                key.0,src,plaintext.len() as u32,
                (&mut info as *mut BcryptAuthenticatedCipherModeInfo).cast(),
                ptr::null_mut(),0,
                dst,plaintext.len() as u32,&mut written,0,
            ))?;
            if written as usize!=plaintext.len(){return Err("encrypted cache length mismatch".into());}
        }
        out[40..56].copy_from_slice(&tag);
        Ok(out)
    })();
    zero_bytes(&mut key_bytes);
    result
}
pub fn decrypt_cache_blob(aad_key:&str,password:&str,blob:&[u8])->Result<Vec<u8>,String>{
    if password.is_empty(){return Err("empty cache decryption password".into());}
    if blob.len()<ENC_CACHE_HEADER_LEN||&blob[..8]!=ENC_CACHE_MAGIC{
        return Err("invalid encrypted cache header".into());
    }
    let iterations=u32::from_le_bytes(blob[8..12].try_into().unwrap());
    if !(10_000..=2_000_000).contains(&iterations){return Err("unsupported cache KDF iterations".into());}
    let salt:[u8;16]=blob[12..28].try_into().unwrap();
    let mut nonce:[u8;12]=blob[28..40].try_into().unwrap();
    let mut tag:[u8;16]=blob[40..56].try_into().unwrap();
    let ciphertext=&blob[ENC_CACHE_HEADER_LEN..];
    if ciphertext.len()>u32::MAX as usize{return Err("encrypted cache payload too large".into());}
    let mut key_bytes=derive_key(&salt,password,iterations)?;
    let mut aad=Vec::with_capacity(40+aad_key.len());
    aad.extend_from_slice(&blob[..40]);
    aad.extend_from_slice(aad_key.as_bytes());
    let mut plain=vec![0u8;ciphertext.len()];
    let result=(||{
        let (alg,mut key_obj)=open_aes_gcm()?;
        let mut key_handle=ptr::null_mut();
        unsafe{
            success(BCryptGenerateSymmetricKey(alg.0,&mut key_handle,key_obj.as_mut_ptr(),key_obj.len() as u32,key_bytes.as_ptr(),key_bytes.len() as u32,0))?;
            let key=SymKey(key_handle);
            let mut info=BcryptAuthenticatedCipherModeInfo{
                cb_size:std::mem::size_of::<BcryptAuthenticatedCipherModeInfo>() as u32,
                dw_info_version:BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO_VERSION,
                pb_nonce:nonce.as_mut_ptr(),
                cb_nonce:nonce.len() as u32,
                pb_auth_data:aad.as_mut_ptr(),
                cb_auth_data:aad.len() as u32,
                pb_tag:tag.as_mut_ptr(),
                cb_tag:tag.len() as u32,
                pb_mac_context:ptr::null_mut(),
                cb_mac_context:0,
                cb_aad:0,
                cb_data:0,
                dw_flags:0,
            };
            let mut written=0u32;
            let src=if ciphertext.is_empty(){ptr::null()}else{ciphertext.as_ptr()};
            let dst=if plain.is_empty(){ptr::null_mut()}else{plain.as_mut_ptr()};
            success(BCryptDecrypt(
                key.0,src,ciphertext.len() as u32,
                (&mut info as *mut BcryptAuthenticatedCipherModeInfo).cast(),
                ptr::null_mut(),0,
                dst,plain.len() as u32,&mut written,0,
            ))?;
            if written as usize!=ciphertext.len(){return Err("decrypted cache length mismatch".into());}
        }
        Ok(plain)
    })();
    zero_bytes(&mut key_bytes);
    result
}

#[cfg(test)]
mod crypto_tests {
    use super::*;
    #[test]
    fn aes_gcm_cache_roundtrip_and_tamper_checks() {
        let secret_pw = "LeafletSecret#2026";
        let plaintext = b"LFDC\x01\0\0\0CONFIDENTIAL_MARKER_948271-payload-data";
        let enc = encrypt_cache_blob("doc-alpha", "key-page-0", secret_pw, plaintext).unwrap();
        assert_eq!(&enc[..8], ENC_CACHE_MAGIC);
        assert!(!enc.windows(b"CONFIDENTIAL_MARKER_948271".len()).any(|w| w == b"CONFIDENTIAL_MARKER_948271"));
        assert!(!enc.windows(secret_pw.len()).any(|w| w == secret_pw.as_bytes()));
        let dec = decrypt_cache_blob("key-page-0", secret_pw, &enc).unwrap();
        assert_eq!(dec, plaintext);

        // Wrong password rejected.
        assert!(decrypt_cache_blob("key-page-0", "WrongPassword", &enc).is_err());
        // Wrong AAD key rejected.
        assert!(decrypt_cache_blob("key-page-1", secret_pw, &enc).is_err());
        // Tampered ciphertext rejected.
        let mut tampered_ct = enc.clone();
        tampered_ct[ENC_CACHE_HEADER_LEN + 2] ^= 0x55;
        assert!(decrypt_cache_blob("key-page-0", secret_pw, &tampered_ct).is_err());
        // Tampered tag rejected.
        let mut tampered_tag = enc.clone();
        tampered_tag[45] ^= 0xAA;
        assert!(decrypt_cache_blob("key-page-0", secret_pw, &tampered_tag).is_err());
        // Unique nonce on each write even for same document.
        let enc2 = encrypt_cache_blob("doc-alpha", "key-page-0", secret_pw, plaintext).unwrap();
        assert_eq!(&enc[12..28], &enc2[12..28]); // same doc salt -> single PBKDF2
        assert_ne!(&enc[28..40], &enc2[28..40]); // fresh random nonce
    }
}


// SDK wrappers supply thread-local contexts. Immutable DLL entry points and
// retained resources can cross threads. Each mutable Job has one owner.
unsafe impl Send for Native {}
unsafe impl Sync for Native {}
unsafe impl Send for Job {}
// Detached native buffers are immutable. Arc keeps both DLLs loaded until drop.
unsafe impl Send for Buffer {}
#[derive(Clone)]
pub struct CapturedJob(Arc<Job>);
unsafe impl Send for CapturedJob {}
unsafe impl Sync for CapturedJob {}
impl Job {
    pub fn can_clone(&self)->bool{self.native.clone_lane.is_some()}
    pub fn captured(self)->CapturedJob{CapturedJob(Arc::new(self))}
}
impl CapturedJob {
    pub fn supports_raster_color_warmup(&self)->bool{
        self.0.native.warm_raster_color.is_some()
    }
    pub fn warm_raster_color(&self,plan:&[u8]){
        if let Some(warm)=self.0.native.warm_raster_color{
            unsafe{warm(self.0.handle,plan.as_ptr(),plan.len());}
        }
    }
    pub fn clone_lane(&self)->Result<Job,String>{
        let source=&self.0;
        let clone=source.native.clone_lane.ok_or("native lane cloning unavailable")?;
        let handle=unsafe{clone(source.handle)};
        if handle.is_null(){return Err(source.native.message());}
        Ok(Job{native:Arc::clone(&source.native),handle,data:ptr::null(),length:0,area:source.area,_captured_source:Some(self.clone())})
    }
}
