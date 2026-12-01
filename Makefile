.DEFAULT_GOAL := all

UV ?= uv
BUILD_DIR := $(CURDIR)/.build
export UV_CACHE_DIR := $(BUILD_DIR)/uv-cache
export UV_PROJECT_ENVIRONMENT := $(BUILD_DIR)/venv
export UFBT_HOME := $(BUILD_DIR)/ufbt
export FBT_TOOLCHAIN_PATH := $(UFBT_HOME)
export CCACHE_DISABLE := 1

APP := esp32_uart_bridge.fap

.PHONY: all clean release
all:
	$(UV) sync --locked --no-managed-python --no-build
	$(UV) run --no-sync --offline python tools/prepare_build.py
	cd dist && sha256sum $(APP) > $(APP).sha256

release: all

clean:
	rm -rf -- "$(BUILD_DIR)" dist
