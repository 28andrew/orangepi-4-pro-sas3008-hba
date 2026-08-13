# DKMS kbuild makefile for MD RAID + device-mapper + dm-crypt on the
# Orange Pi 4 Pro vendor kernel, which ships without CONFIG_MD,
# CONFIG_BLK_DEV_DM, CONFIG_DM_CRYPT, or CONFIG_CRYPTO_XTS.
# The md/ subdir uses the stock kernel Makefile; the CONFIG_* switches
# are passed on the make command line from dkms.conf so the build does
# not depend on the target kernel's .config having them set.

obj-m += md/
obj-m += crypto/
