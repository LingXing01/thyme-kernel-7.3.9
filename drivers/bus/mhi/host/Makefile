obj-$(CONFIG_MHI_BUS) += mhi.o
mhi-y := init.o main.o pm.o boot.o
mhi-$(CONFIG_MHI_BUS_DEBUG) += debugfs.o

obj-$(CONFIG_MHI_BUS_PCI_GENERIC) += mhi_pci_generic.o
mhi_pci_generic-y += pci_generic.o

# disabled in 139: userspace RO Sahara over mhi_wwan_ctrl

obj-$(CONFIG_MHI_BUS_PCI_GENERIC) += thyme_efs152.o
