SUMMARY = "The phone in the car: calls, contacts and recent calls; process and view"
HOMEPAGE = "https://github.com/ivx-dev/ivx-phone-plugin"
# Parts of its presenter are ported from TrailCurrent Godwit (MIT, NOTICE).
LICENSE = "Apache-2.0 & MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/Apache-2.0;md5=89aea4e17d99a7cacdbeed46a0096b10"
PV = "0.1+git"

IVX_PHONE_GIT ??= "github.com/ivx-dev/ivx-phone-plugin.git"
IVX_PHONE_PROTOCOL ??= "https"
IVX_PHONE_BRANCH ??= "main"
# SRCREV_own and SRCREV_hmi are the image's. That of hmi is the image's own commit of ivx-hmi: IVI Core refuses a view of another interface.
SRC_URI = "git://${IVX_PHONE_GIT};protocol=${IVX_PHONE_PROTOCOL};branch=${IVX_PHONE_BRANCH};name=own;destsuffix=own \
           git://github.com/ivx-dev/ivx-hmi.git;protocol=https;branch=main;name=hmi;destsuffix=hmi"
SRCREV_FORMAT = "own_hmi"
S = "${UNPACKDIR}/own"

inherit qt6-cmake pkgconfig python3native systemd ivx-plugin
# systemd: its library, with which the process speaks D-Bus.
DEPENDS = "qtbase qtbase-native qtdeclarative qtdeclarative-native theia-node artheia-native nanopb-generator-native protobuf-native nanopb-runtime systemd"
EXTRA_OECMAKE += "-DIVX_HMI=${UNPACKDIR}/hmi"

# ivx-phone.service is installed by the plugin's own CMake (UNITS); the rest of the system part is here (README.md beside this).
PART = "${S}/yocto/recipes-ivx/ivx-plugin-phone/files"
do_install:append() {
    install -Dm 0644 ${PART}/ivx-phone-obex.service ${D}${systemd_system_unitdir}/ivx-phone-obex.service
    install -Dm 0644 ${PART}/org.bluez.obex.service ${D}${datadir}/dbus-1/system-services/org.bluez.obex.service
    install -Dm 0644 ${PART}/ivx-phone.conf ${D}${datadir}/dbus-1/system.d/ivx-phone.conf
    install -Dm 0644 ${PART}/phone.yaml ${D}${sysconfdir}/ivx/services.d/phone.yaml
}

# The plugin's package has files in the plugin's own places alone. What starts it is of ivx-phone-system: a bundle brings that.
SYSTEM = "ivx-phone-system"
PACKAGES = "${PN}-dbg ${SYSTEM} ${PN}"
SUMMARY:${SYSTEM} = "What starts the phone's plugin, and what lets it speak to the phone's daemons"
FILES:${SYSTEM} = "${systemd_system_unitdir} ${datadir}/dbus-1 ${sysconfdir}/ivx/services.d"
SYSTEMD_PACKAGES = "${SYSTEM}"
SYSTEMD_SERVICE:${SYSTEM} = "ivx-phone.service"
RDEPENDS:${SYSTEM} = "ivx-service-users bluez5 bluez5-obex ofono"
FILES:${PN} = "${datadir}/ivx/plugins/phone ${libexecdir}/ivx/phone"
RDEPENDS:${PN} = "ivx-system-ui ${SYSTEM}"
# The view is in the plugin's folder, not below libdir (ivx-hmi ivi-core/README.md).
INSANE_SKIP:${PN} += "libdir"
INSANE_SKIP:${PN}-dbg += "libdir"
DEBUG_PREFIX_MAP:append = " -ffile-prefix-map=${UNPACKDIR}/hmi=${TARGET_DBGSRC_DIR}/hmi"
