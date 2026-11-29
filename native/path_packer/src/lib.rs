//! Shared compiler core and optional CPython bindings.
pub mod scene_compiler;
#[cfg(feature="python")]
include!("python_extension.rs");

#[cfg(all(windows,feature="python"))]
#[no_mangle]
pub unsafe extern "C" fn leaflet_unpack_image(
    input:*const u8, input_len:usize, output:*mut u8, output_len:usize,
)->u32 {
    // The renderer supplies disjoint, live buffers of the validated sizes.
    if input.is_null() || output.is_null() || input_len==0 ||
        input_len>=output_len || output_len>128*1024*1024 {
        return 0;
    }
    let input=unsafe{std::slice::from_raw_parts(input,input_len)};
    let output=unsafe{std::slice::from_raw_parts_mut(output,output_len)};
    u32::from(lz4_flex::block::decompress_into(input,output).ok()==Some(output_len))
}
