# Entry points for the operating environment. The library itself needs only CMake
# (README.md). docs/arch-packages.md and docs/live-image.md describe the variables.
scripts := distribution/arch/scripts
export AIOS_BUILD_DIR ?= $(CURDIR)/build-arch
export AIOS_OUT_DIR ?= $(AIOS_BUILD_DIR)/out
export AIOS_CACHE_DIR ?= $(AIOS_BUILD_DIR)/cache

PROFILE ?= desktop
SECONDS ?= 600
TIME ?= short
suffix := $(if $(filter-out desktop,$(PROFILE)),-$(PROFILE))

.PHONY: help builder snapshot packages packages-check packages-check-only desktop-check desktop-soak soak live-image live-image-check qemu-test qualify clean-build
help:
	@echo "make builder           isolated Arch root with all build tools (needs root, 6 GB)"
	@echo "make packages          Arch packages of the committed source"
	@echo "make packages-check    ... and install, use and remove them in another root"
	@echo "make packages-check-only   ... for packages that are there"
	@echo "make desktop-check     desktop tests and screenshots on a virtual display"
	@echo "make desktop-soak      desktop and runtime in use together for SECONDS (default 600)"
	@echo "make soak              the runtime alone; TIME=short|extended|8h|24h (no builder needed)"
	@echo "make live-image        bootable image from the packages (8 GB more)"
	@echo "                       PROFILE=core|desktop|extended, here and in the next two"
	@echo "make live-image-check  examine the image without starting it"
	@echo "make qemu-test         start the image in virtual machines and use it (ONLY=scenario,...)"
	@echo "make snapshot NAME=n   keep all packages for building again offline (3 GB)"
	@echo "make qualify           all of the above from the last commit, with a receipt"
	@echo "make clean-build       remove $(AIOS_BUILD_DIR), after asking"
builder:
	$(scripts)/builder.sh create
packages:
	$(scripts)/packages.sh
packages-check:
	$(scripts)/packages.sh --check
packages-check-only:
	$(scripts)/builder.sh run bash /aios/$(scripts)/package_check.sh
desktop-check:
	$(scripts)/desktop_check.sh
desktop-soak:
	$(scripts)/desktop_check.sh --soak $(SECONDS)
soak:
	benchmarks/soak.sh $(TIME)
live-image:
	$(scripts)/live_image.sh --profile $(PROFILE)
live-image-check:
	$(scripts)/builder.sh run python3 /aios/$(scripts)/image_check.py /out/image$(suffix)
qemu-test:
	$(scripts)/builder.sh run python3 /aios/$(scripts)/qemu_test.py --image /out/image$(suffix) $(if $(ONLY),--only $(ONLY))
snapshot:
	$(scripts)/snapshot.sh save "$(NAME)"
qualify:
	$(scripts)/qualify.sh
clean-build:
	$(scripts)/clean.sh
