use std::mem::ManuallyDrop;

use windows::core::{Error, Interface, Result};
use windows::Win32::{
    Foundation::E_FAIL,
    Graphics::{
        Direct2D::{Common::*, *},
        Direct3D11::{ID3D11Device, ID3D11DeviceContext, ID3D11Resource, D3D11_BIND_RENDER_TARGET,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT},
        Direct3D11on12::{D3D11On12CreateDevice, ID3D11On12Device, D3D11_RESOURCE_FLAGS},
        Direct3D12::*,
        Dxgi::{Common::{DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_SAMPLE_DESC}, IDXGIDevice, IDXGISurface},
    },
};

pub struct SharedTarget {
    texture: ID3D12Resource,
    footprint: D3D12_PLACED_SUBRESOURCE_FOOTPRINT,
    wrapped: [Option<ID3D11Resource>; 1],
    interop: ID3D11On12Device,
    immediate: ID3D11DeviceContext,
    context: ID2D1DeviceContext,
    marker: ID2D1SolidColorBrush,
}

impl SharedTarget {
    pub unsafe fn new(device: &ID3D12Device, queue: &ID3D12CommandQueue,
                      width: u32, height: u32, row_pitch: u32) -> Result<Self> {
        let format = DXGI_FORMAT_B8G8R8A8_UNORM;
        let mut texture = None;
        device.CreateCommittedResource(
            &D3D12_HEAP_PROPERTIES {
                Type: D3D12_HEAP_TYPE_DEFAULT, CreationNodeMask: 1, VisibleNodeMask: 1,
                ..Default::default()
            },
            D3D12_HEAP_FLAG_NONE,
            &D3D12_RESOURCE_DESC {
                Dimension: D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                Width: width.into(), Height: height, DepthOrArraySize: 1, MipLevels: 1,
                Format: format, SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
                Flags: D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                ..Default::default()
            },
            D3D12_RESOURCE_STATE_COPY_DEST, None, &mut texture,
        )?;
        let texture = texture.ok_or_else(|| Error::from(E_FAIL))?;
        let mut d3d11: Option<ID3D11Device> = None;
        let mut immediate = None;
        D3D11On12CreateDevice(device, D3D11_CREATE_DEVICE_BGRA_SUPPORT.0 as u32, None,
            Some(&[Some(queue.cast()?)]), 0, Some(&mut d3d11), Some(&mut immediate), None)?;
        let d3d11 = d3d11.ok_or_else(|| Error::from(E_FAIL))?;
        let immediate = immediate.ok_or_else(|| Error::from(E_FAIL))?;
        let interop: ID3D11On12Device = d3d11.cast()?;
        let mut resource: Option<ID3D11Resource> = None;
        interop.CreateWrappedResource(&texture, &D3D11_RESOURCE_FLAGS {
            BindFlags: D3D11_BIND_RENDER_TARGET.0 as u32,
            ..Default::default()
        }, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE, &mut resource)?;
        let surface: IDXGISurface = resource.as_ref().ok_or_else(|| Error::from(E_FAIL))?.cast()?;
        let dxgi: IDXGIDevice = d3d11.cast()?;
        let context = D2D1CreateDevice(&dxgi, None)?.CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE)?;
        let target = context.CreateBitmapFromDxgiSurface(&surface, Some(&D2D1_BITMAP_PROPERTIES1 {
            pixelFormat: D2D1_PIXEL_FORMAT { format, alphaMode: D2D1_ALPHA_MODE_PREMULTIPLIED },
            dpiX: 96., dpiY: 96.,
            bitmapOptions: D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            ..Default::default()
        }))?;
        context.SetTarget(&target);
        context.SetDpi(96., 96.);
        let marker = context.CreateSolidColorBrush(&D2D1_COLOR_F {
            r: 1., g: 0., b: 1., a: 1.,
        }, None)?;
        let footprint = D3D12_PLACED_SUBRESOURCE_FOOTPRINT {
            Offset: 0,
            Footprint: D3D12_SUBRESOURCE_FOOTPRINT {
                Format: format, Width: width, Height: height, Depth: 1, RowPitch: row_pitch,
            },
        };
        Ok(Self { texture, footprint, wrapped: [resource], interop, immediate, context, marker })
    }

    pub fn texture(&self) -> &ID3D12Resource {
        &self.texture
    }

    unsafe fn copy(&self, list: &ID3D12GraphicsCommandList, buffer: &ID3D12Resource, to_target: bool) {
        let mut texture = D3D12_TEXTURE_COPY_LOCATION {
            pResource: ManuallyDrop::new(Some(self.texture.clone())),
            Type: D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
            Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 { SubresourceIndex: 0 },
        };
        let mut buffer = D3D12_TEXTURE_COPY_LOCATION {
            pResource: ManuallyDrop::new(Some(buffer.clone())),
            Type: D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 { PlacedFootprint: self.footprint },
        };
        let (dst, src) = if to_target { (&texture, &buffer) } else { (&buffer, &texture) };
        list.CopyTextureRegion(dst, 0, 0, 0, src, None);
        ManuallyDrop::drop(&mut buffer.pResource);
        ManuallyDrop::drop(&mut texture.pResource);
    }

    pub unsafe fn upload_pixels(&self, list: &ID3D12GraphicsCommandList, buffer: &ID3D12Resource) {
        self.copy(list, buffer, true);
    }

    pub unsafe fn read_pixels(&self, list: &ID3D12GraphicsCommandList, buffer: &ID3D12Resource) {
        self.copy(list, buffer, false);
    }

    pub unsafe fn draw_marker(&self) -> Result<()> {
        self.interop.AcquireWrappedResources(&self.wrapped);
        self.context.BeginDraw();
        self.context.FillRectangle(&D2D_RECT_F {
            left: 0., top: 0., right: 8., bottom: 8.,
        }, &self.marker);
        let result = self.context.EndDraw(None, None);
        self.interop.ReleaseWrappedResources(&self.wrapped);
        self.immediate.Flush();
        result
    }
}
