// UEShaderCache - stable identity for D3D12 pipeline state descriptions
#pragma once
#include "common.h"
#include <d3d12.h>

namespace usc::psohash {

// Root signatures are identified by their serialized blob, not their address.
void RememberRootSignature(void* rootSignature, const void* blob, size_t length);

// Padding bytes and unused render-target slots are ignored: applications are not
// required to zero them. For zero-filled descriptions the values match version 1.0,
// so libraries written by 1.0 stay usable.
uint64_t HashGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
uint64_t HashCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);
// Returns 0 when the stream has a subobject we do not understand (do not cache).
uint64_t HashStream(const D3D12_PIPELINE_STATE_STREAM_DESC& desc);

} // namespace usc::psohash
