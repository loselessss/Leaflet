#define ScratchSignature "RootConstants(num32BitConstants=1, b0), SRV(t0), UAV(u0)"

cbuffer Parameters : register(b0) { uint wordCount; }
ByteAddressBuffer payload : register(t0);
RWByteAddressBuffer partial : register(u0);
groupshared uint groupChecksum[128];

[RootSignature(ScratchSignature)]
[numthreads(128, 1, 1)]
void ScratchChecksum(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint value = 0;
    for (uint i = id.x; i < wordCount; i += 64 * 128) {
        uint word = payload.Load(i * 4) ^ (i * 0x9e3779b9u);
        word = (word ^ (word >> 16)) * 0x85ebca6bu;
        uint rotation = i & 31;
        value ^= (word << rotation) | (word >> ((32 - rotation) & 31));
    }
    groupChecksum[lane] = value;
    GroupMemoryBarrierWithGroupSync();
    for (uint step = 64; step > 0; step >>= 1) {
        if (lane < step) groupChecksum[lane] ^= groupChecksum[lane + step];
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0) partial.Store(group.x * 4, groupChecksum[0]);
}
