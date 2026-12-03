################################################################################
#
# kvs-webrtc-sdk
#
################################################################################

# The version porchlight-call was written and measured against in WSL.
KVS_WEBRTC_SDK_VERSION = 1.20.1
KVS_WEBRTC_SDK_SITE = $(call github,awslabs,amazon-kinesis-video-streams-webrtc-sdk-c,v$(KVS_WEBRTC_SDK_VERSION))
KVS_WEBRTC_SDK_LICENSE = Apache-2.0
KVS_WEBRTC_SDK_LICENSE_FILES = LICENSE NOTICE
KVS_WEBRTC_SDK_INSTALL_STAGING = YES
KVS_WEBRTC_SDK_DEPENDENCIES = host-pkgconf libopenssl libsrtp

# The SDK builds three of its dependencies itself, at configure time, each
# as a separate CMake run, cloning the version it pins from GitHub:
#
#   libwebsockets 4.3.10 - and it has to be this one, not Buildroot's
#       4.4.1. Against another libwebsockets (Ubuntu's 4.3.3, in WSL) every
#       join waited ~3 s for the signaling thread to let the request out,
#       and AWS's offer came 4.5-5 s after the socket instead of 0.6.
#   usrsctp - its CMake requires it even with data channels off.
#   producer-c 1.6.4, which brings kvsCommonLws (the IoT credentials
#   provider) and PIC.
#
# Cloning while configuring is not how Buildroot means packages to fetch;
# vendoring the three as extra downloads would make the build offline. Until
# then a build of this package needs the network.
#
# Those nested CMake runs are not handed the toolchain - the SDK's
# build_dependency() passes a fixed list of arguments. CMake 3.21 and later
# read CMAKE_TOOLCHAIN_FILE from the environment as the default for any build
# that names none, so setting it here makes every one of them a cross build
# with Buildroot's compiler and sysroot. Needed for the configure step (where
# build_dependency runs) and the build step (where ExternalProject's own
# configure runs).
KVS_WEBRTC_SDK_CONF_ENV = CMAKE_TOOLCHAIN_FILE=$(HOST_DIR)/share/buildroot/toolchainfile.cmake
KVS_WEBRTC_SDK_BUILD_ENV = $(KVS_WEBRTC_SDK_CONF_ENV)

# Where the SDK puts what it builds for itself. Inside the sysroot, because
# Buildroot's toolchain file confines library searches to it - a prefix in
# the build directory would be searched under staging and never found.
KVS_WEBRTC_SDK_OPEN_SRC = $(STAGING_DIR)/usr

KVS_WEBRTC_SDK_CONF_OPTS = \
	-DBUILD_DEPENDENCIES=OFF \
	-DBUILD_WEBSOCKETS=ON \
	-DBUILD_USRSCTP=ON \
	-DBUILD_SRTP=OFF \
	-DENABLE_DATA_CHANNEL=OFF \
	-DUSE_OPENSSL=ON \
	-DBUILD_SAMPLE=OFF \
	-DBUILD_TEST=OFF \
	-DOPEN_SRC_INSTALL_PREFIX=$(KVS_WEBRTC_SDK_OPEN_SRC)

# The SDK's own install rules cover its two libraries and its headers. The
# libraries it built for itself landed in staging only; the call needs the
# shared ones on the device too. usrsctp and PIC are static, linked in.
define KVS_WEBRTC_SDK_INSTALL_BUILT_DEPENDENCIES
	cp -a $(STAGING_DIR)/usr/lib/libwebsockets.so* \
		$(STAGING_DIR)/usr/lib/libkvsCommonLws.so* \
		$(TARGET_DIR)/usr/lib/
endef
KVS_WEBRTC_SDK_POST_INSTALL_TARGET_HOOKS += KVS_WEBRTC_SDK_INSTALL_BUILT_DEPENDENCIES

$(eval $(cmake-package))
