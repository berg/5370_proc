#!/bin/sh
# wrapper for running the 5370 app

DEV=5370

# hack to see if we're running on a BBB
if test ! -f /etc/dogtag; then
	$*
	exit 0
fi

# Kernels newer than 3.8 have U-Boot apply our pinmux overlay at boot (see unix_env/uenv-setup.sh
# and "make install"), so there's nothing to load at runtime -- just check that it happened.
if ! ls /sys/devices/bone_capemgr.*/slots >/dev/null 2>&1 ; then
	if test ! -e /proc/device-tree/chosen/overlays/BB-HP5370-00A0 ; then
		echo "BB-HP5370-00A0 overlay not loaded. Run 'make install' (adds it to /boot/uEnv.txt) and reboot."
		exit 1
	fi
	if test ! -e /dev/uio0 ; then
		modprobe uio_pruss 2>/dev/null
	fi
	$*
	exit $?
fi

echo DEBIAN 7
SLOTS=`ls /sys/devices/bone_capemgr.*/slots`

DEVID=cape-bone-${DEV}

DEV_PRU=${DEV}-P
DEVID_PRU=cape-bone-${DEV_PRU}

CAPE=${DEVID}-00A0
PRU=${DEVID_PRU}-00A0

# cape
if test \( ! -f /lib/firmware/${CAPE}.dtbo \) -o \( /lib/firmware/${CAPE}.dts -nt /lib/firmware/${CAPE}.dtbo \) ; then
	echo compile ${DEV} device tree;
	(cd /lib/firmware; dtc -O dtb -o ${CAPE}.dtbo -b 0 -@ ${CAPE}.dts);
# don't unload old slot because this is known to cause panics; must reboot
fi

if ! grep -q ${DEVID} ${SLOTS} ; then
	echo load ${DEV} device tree;
	echo ${DEVID} > ${SLOTS};
fi

# PRU
if test \( ! -f /lib/firmware/${PRU}.dtbo \) -o \( /lib/firmware/${PRU}.dts -nt /lib/firmware/${PRU}.dtbo \) ; then
	echo compile ${DEV_PRU} device tree;
	(cd /lib/firmware; dtc -O dtb -o ${PRU}.dtbo -b 0 -@ ${PRU}.dts);
# don't unload old slot because this is known to cause panics; must reboot
fi

if ! grep -q ${DEVID_PRU} ${SLOTS} ; then
	echo load ${DEV_PRU} device tree;
	echo ${DEVID_PRU} > ${SLOTS};
fi

$*
