#!/bin/sh
# Cross-compile hp5370d and package it as an armhf .deb. Runs inside the build container
# (see build.sh), from the repository root. Output: out/hp5370d_<version>-1_armhf.deb
set -e
cd "$(dirname "$0")/.."
FW=firmware/5370
OUT=out
STAGE=$OUT/deb-stage

# every make call must see the same settings (the build directory depends on the target)
MAKEVARS="CROSS_COMPILE=arm-linux-gnueabihf- PREFIX=/usr LIBDIR=/usr/lib/hp5370d UNITDIR=/usr/lib/systemd/system"
make -C $FW $MAKEVARS clean
make -C $FW $MAKEVARS -j"$(nproc)" all
VERSION=$(make -s -C $FW version)

rm -rf $STAGE && mkdir -p $STAGE/DEBIAN
make -C $FW $MAKEVARS install-files DESTDIR="$(pwd)/$STAGE"
arm-linux-gnueabihf-readelf -h $STAGE/usr/bin/hp5370d | grep -q "Machine: *ARM$" || { echo "packaged binary is not armhf" >&2; exit 1; }
arm-linux-gnueabihf-strip $STAGE/usr/bin/hp5370d

cat > $STAGE/DEBIAN/control <<EOF
Package: hp5370d
Version: $VERSION-1
Architecture: armhf
Maintainer: 5370_proc project
Depends: libc6 (>= 2.34)
Section: misc
Priority: optional
Description: HP 5370A/B processor board replacement (BeagleBone Black)
 Runs the original HP 5370 firmware on a 6800 interpreter and drives the instrument bus
 through the PRU. Installs the BB-HP5370-00A0 pinmux overlay, adds it to /boot/uEnv.txt
 and enables hp5370d.service.
EOF

cat > $STAGE/DEBIAN/postinst <<'EOF'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
	DT=${HP5370_DT:-/proc/device-tree}		# overridable for testing
	if ls "$DT/" 2>/dev/null | grep -q . && [ -f /boot/uEnv.txt ]; then
		/usr/lib/hp5370d/hp5370-setup
		if [ -e /proc/device-tree/chosen/overlays/BB-HP5370-00A0 ]; then
			systemctl restart hp5370d.service || true
		else
			echo "hp5370d: reboot to load the pinmux overlay; the service starts after that."
		fi
	else
		echo "hp5370d: not running on a BeagleBone; run /usr/lib/hp5370d/hp5370-setup there."
	fi
fi
EOF

cat > $STAGE/DEBIAN/prerm <<'EOF'
#!/bin/sh
set -e
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
	systemctl disable --now hp5370d.service || true
fi
EOF

cat > $STAGE/DEBIAN/postrm <<'EOF'
#!/bin/sh
set -e
if [ "$1" = purge ]; then
	rm -f /lib/firmware/BB-HP5370-00A0.dtbo
	echo "hp5370d: /boot/uEnv.txt still loads the overlay; the original is /boot/uEnv.txt.pre-5370"
fi
EOF
chmod 0755 $STAGE/DEBIAN/postinst $STAGE/DEBIAN/prerm $STAGE/DEBIAN/postrm

DEB=$OUT/hp5370d_${VERSION}-1_armhf.deb
fakeroot dpkg-deb --build -Zxz $STAGE $DEB >/dev/null
rm -rf $STAGE
echo "built $DEB"
dpkg-deb --contents $DEB | awk '{print "  " $6 ($7 ? " " $7 " " $8 : "")}'
