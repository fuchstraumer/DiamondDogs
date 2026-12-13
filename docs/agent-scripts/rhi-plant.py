import shutil
import sys

root = 'C:/SoftwareDev/DiamondDogs/modules/RhiResources/src/'
backup = 'C:/SoftwareDev/DiamondDogs/docs/agent-scripts/logs/rhi-plant-backup/'
files = ['ResourceContextImpl.cpp', 'TransferSystem.cpp']
mode = sys.argv[1]


def edit(name, old, new):
    p = root + name
    s = open(p, encoding='utf-8').read()
    assert s.count(old) == 1, (name, old[:80])
    open(p, 'w', encoding='utf-8', newline='').write(s.replace(old, new))


if mode == 'restore':
    for f in files:
        shutil.copyfile(backup + f, root + f)
    print('restored')
    sys.exit(0)

import os
os.makedirs(backup, exist_ok=True)
for f in files:
    if not os.path.exists(backup + f):
        shutil.copyfile(root + f, backup + f)

if mode == 'A':
    # 1: destroys ignore consumer timelines
    edit('ResourceContextImpl.cpp', '''        if (slot.Semaphore != 0u && slot.PendingValue > slot.CompletedValue)''',
         '''        if (false && slot.Semaphore != 0u && slot.PendingValue > slot.CompletedValue) // PLANTED''')
    # 2: one counter read per reply
    edit('TransferSystem.cpp', '''        for (const std::shared_ptr<ResourceTransferReply>& reply : batch.Replies)
        {
            reply->setStatus(MessageReply::Status::Completed);
        }''', '''        for (const std::shared_ptr<ResourceTransferReply>& reply : batch.Replies)
        {
            uint64_t perReply = 0u; // PLANTED
            [[maybe_unused]] const VkResult r = vkGetSemaphoreCounterValue(device->Handle().As<VkDevice>(), timeline, &perReply);
            completionReads.fetch_add(1, std::memory_order_relaxed);
            reply->setStatus(MessageReply::Status::Completed);
        }''')
    # 4: destroys ignore the last transfer ticket
    edit('ResourceContextImpl.cpp', '''    if (lastTicket != nullptr && lastTicket->Value > transferSystem.CompletedTicket())''',
         '''    if (false && lastTicket != nullptr && lastTicket->Value > transferSystem.CompletedTicket()) // PLANTED''')
elif mode == 'B':
    # 3: shutdown skips the retirement queue
    edit('ResourceContextImpl.cpp', '''    for (RetiringResource& entry : retiring)
    {
        retire(entry);
    }''', '''    for (RetiringResource& entry : retiring) // PLANTED
    {
        (void)entry;
    }''')
print('planted', mode)
