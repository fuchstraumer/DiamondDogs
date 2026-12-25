module LoomAddressTest;
import LodestoneAttributes;
import LodestoneBuffers;

// The device address cases that only the Bind tests need. `mixed` has plain data beside its address, which Loom refuses
// on spirv-modern-mutable (LM313). No entry point reads spare.Unread: its address stays 0, and the block is still a
// block of addresses.

struct MixedState
{
    ReadBuffer<uint> Items;
    uint Count;
};

struct SpareState
{
    ReadBuffer<uint> Unread;
    ReadWriteBuffer<uint> Written;
};

BindingGroup<MixedState> mixed;
BindingGroup<SpareState> spare;
// the cook gives every module of one library one globalParams host struct, so this has the name of LoomAddresses' buffer
uniform ReadBuffer<uint> Uploaded;

[shader("compute")]
[numthreads(64, 1, 1)]
void MixedCS(uint3 threadId : SV_DispatchThreadID)
{
    if (threadId.x >= mixed.Count)
    {
        return;
    }

    spare.Written[threadId.x] = mixed.Items[threadId.x];
}

[shader("compute")]
[numthreads(64, 1, 1)]
void SpareCS(uint3 threadId : SV_DispatchThreadID)
{
    spare.Written[threadId.x] = Uploaded[threadId.x];
}
