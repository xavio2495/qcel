#!/usr/bin/env bash
# O3 step 3 (K0 on Arm): with the PCI server enumerating edu through our ECAM module, edu is attached to one SMMU object that maps buffer A
# only. DMA inside the mapping must work and DMA outside it (or after the mapping is removed) must be blocked, with QEMU's own SMMUv3
# trace as the evidence: the blocked transfers appear as aborted translations and recorded events, counted below.
#   heavy <who> o3-k0 -- image/o3/k0.sh
here=$(cd "$(dirname "$0")" && pwd)
. ~/projects/qnx/env.sh >/dev/null
vm=${QNX_VM_DIR_ARM:-$QCEL_VM_ROOT/qcel-o3}
rm -f "$vm/trace.log"
O3_EDU="edu,dma_mask=0xffffffff" O3_TRACE="trace:smmuv3_translate_abort,trace:smmuv3_translate_success,trace:smmuv3_record_event,trace:smmuv3_translate_bypass,trace:smmuv3_translate_disable,trace:smmuv3_cmdq_consume_error,trace:smmuv3_trigger_irq" \
 "$here/run.sh" \
 "export PCI_SLOG_MODULE=/proc/boot/pci_slog2.so PCI_HW_MODULE=/proc/boot/pci_hw-qcel_ecam.so PCI_CAP_MODULE_DIR=/proc/boot PCI_HW_CONFIG_FILE=/proc/boot/virt.cfg PCI_SERVER_BUSCFG_MODULE=/proc/boot/pci_server-buscfg-generic.so.3.0 QCEL_PCI_MEM=0x10000000:0x2eff0000 QCEL_PCI_IO=0x3eff0000:0x10000; pci-server -c; echo pci-server rc=\$?" \
 "for v in 1; do echo === smmuman config \$v; cat /proc/boot/virt\$v.smmu; smmuman @/proc/boot/virt\$v.smmu & sleep 4; /proc/boot/k0_smmu_edu; echo k0 rc=\$?; slay -f smmuman; sleep 2; done"
rc=$?
t="$vm/trace.log"
if [ -f "$t" ]; then
    echo "O3 smmu-translations-aborted: $(grep -c smmuv3_translate_abort "$t")"
    echo "O3 smmu-translations-succeeded: $(grep -c smmuv3_translate_success "$t")"
    echo "O3 smmu-events-recorded: $(grep -c smmuv3_record_event "$t") ($(grep -o 'smmuv3_record_event.*' "$t" | sed 's/sid=0x[0-9a-f]*//' | sort | uniq -c | tr -s ' ' | tr '\n' ';'))"
    echo "O3 smmu-irqs-triggered: $(grep -c smmuv3_trigger_irq "$t")"
    echo "O3 smmu-event-sample: $(grep smmuv3_record_event "$t" | head -2 | tr '\n' '|')"
    sids=$(grep smmuv3_record_event "$t" | grep -o 'sid=0x[0-9a-f]*' | sort | uniq -c | tr -s ' ' | tr '\n' ';')
    echo "O3 smmu-fault-events-by-stream: $sids"
fi
exit $rc
