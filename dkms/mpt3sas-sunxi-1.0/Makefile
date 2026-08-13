# DKMS kbuild makefile for the SAS3008 HBA stack on the Orange Pi 4 Pro
# vendor kernel, which ships without CONFIG_IRQ_POLL, CONFIG_RAID_ATTRS,
# CONFIG_SCSI_SAS_ATTRS, or CONFIG_SCSI_MPT3SAS.
#
# irq_poll.o is a local tasklet-based shim, not the in-tree lib/irq_poll.c
# (see irq_poll.c header comment). mpt3sas/ carries a local patch to
# _base_alloc_irq_vectors() enabling plain-MSI fallback for the sunxi
# PCIe host, whose MSI irq domain does not support MSI-X.

obj-m += irq_poll.o
obj-m += raid_class.o
obj-m += scsi_transport_sas.o
# hwmon core (CONFIG_HWMON is unset in the vendor kernel); needed for the
# IOC-temperature sensor our mpt3sas registers
obj-m += hwmon.o
obj-m += mpt3sas/
