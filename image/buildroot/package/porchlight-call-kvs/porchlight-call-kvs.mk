################################################################################
#
# porchlight-call-kvs
#
################################################################################

# Built from this repository, like porchlightd: the program and the image
# change together, in one commit.
PORCHLIGHT_CALL_KVS_VERSION = local
PORCHLIGHT_CALL_KVS_SITE = $(BR2_EXTERNAL_PORCHLIGHT_PATH)/../../call
PORCHLIGHT_CALL_KVS_SITE_METHOD = local
PORCHLIGHT_CALL_KVS_LICENSE = Proprietary
PORCHLIGHT_CALL_KVS_DEPENDENCIES = host-pkgconf kvs-webrtc-sdk gstreamer1 gst1-plugins-base

# The SDK, and what it built for itself, are in staging under /usr. The unit
# tests run in WSL, not here: they would need GoogleTest fetched mid-build.
PORCHLIGHT_CALL_KVS_CONF_OPTS = \
	-DKVS_SDK_ROOT=$(STAGING_DIR)/usr \
	-DPORCHLIGHT_CALL_TESTS=OFF

# Installs /usr/bin/porchlight-call and /usr/share/porchlight/kvs-roots.pem,
# by call/CMakeLists.txt's own install rules.
$(eval $(cmake-package))
