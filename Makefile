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
# A target plan names its profile itself (docs/target-builds.md).
ifneq ($(if $(PLAN),$(shell grep -s '^  "mode": "target"' "$(PLAN)")),)
suffix := -target-$(shell sed -n 's/^  "digest": "\([0-9a-f]\{12\}\).*/\1/p' "$(PLAN)")
endif
suffix := $(suffix)$(if $(BROWSER),-browser)

.PHONY: help builder snapshot packages packages-check packages-check-only target-plan desktop-check desktop-soak soak live-image live-image-check qemu-test qualify clean-build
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
	@echo "                       BROWSER=1, here and in the next two: with the optional browser engine"
	@echo "make target-plan       what TARGET=host or TARGET=inventory.json needs; PLAN=new.json keeps it"
	@echo "                       PLAN=file.json, here and in the next ones, uses it"
	@echo "make live-image-check  examine the image without starting it"
	@echo "make qemu-test         start the image in virtual machines and use it (ONLY=scenario,...)"
	@echo "make workload-vm KERNEL=vmlinuz   managed workloads under real control groups, in a"
	@echo "                       machine with nothing else (needs QEMU, static C library)"
	@echo "make snapshot NAME=n   keep all packages for building again offline (3 GB)"
	@echo "make qualify           all of the above from the last commit, with a receipt"
	@echo "make usb              interactive USB deployment planner"
	@echo "make usb-list         discover external storage devices"
	@echo "make usb-wheel        compile verified ISO into deployment bundle"
	@echo "make usb-check        verify USB deployment bundle"
	@echo "make usb-tests        deployment regression suite"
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
	$(scripts)/live_image.sh $(if $(PLAN),--target-plan "$(PLAN)",--profile $(PROFILE)) $(if $(BROWSER),--with-browser)
target-plan:
	$(or $(PYTHON),python3) -B distribution/deployment/target_plan.py plan $(if $(filter host,$(or $(TARGET),host)),--target-host,--target-snapshot "$(TARGET)") --profile $(PROFILE) $(if $(PLAN),--output "$(PLAN)",--dry-run)
live-image-check:
	$(scripts)/builder.sh run python3 /aios/$(scripts)/image_check.py /out/image$(suffix)
qemu-test:
	$(scripts)/builder.sh run python3 /aios/$(scripts)/qemu_test.py --image /out/image$(suffix) $(if $(ONLY),--only $(ONLY))
# Its files are built by the ordinary build; QEMU may be that of the builder (docs/managed-workloads.md).
WORKLOAD_BUILD ?= $(AIOS_BUILD_DIR)/workloads
.PHONY: workload-vm workload-vm-programs
workload-vm-programs:
	cmake -S . -B "$(WORKLOAD_BUILD)" -DCMAKE_BUILD_TYPE=Release >/dev/null
	cmake --build "$(WORKLOAD_BUILD)" --target workload_vm_programs -j 4
workload-vm: workload-vm-programs
	python3 qualification/workloads/contained_vm.py --kernel "$(KERNEL)" --build "$(WORKLOAD_BUILD)/vm"
snapshot:
	$(scripts)/snapshot.sh save "$(NAME)"
qualify:
	$(scripts)/qualify.sh
clean-build:
	$(scripts)/clean.sh


# AIOS portable deployment entry points
USB_BUNDLE ?= $(AIOS_OUT_DIR)/usb-bundle
PYTHON ?= python3

.PHONY: usb usb-list usb-check usb-tests

usb:
	$(PYTHON) -u distribution/deployment/frontend.py --bundle "$(USB_BUNDLE)"

usb-list:
	tools/aios-usb list

usb-check:
	tools/aios-usb verify "$(USB_BUNDLE)"

usb-tests:
	cd distribution/deployment && PYTHONDONTWRITEBYTECODE=1 $(PYTHON) -m unittest discover -v


# AIOS wheel build entry point
USB_RELEASE_DIR ?= $(AIOS_OUT_DIR)/image$(suffix)
USB_SOURCE_COMMIT ?= $(shell git rev-parse HEAD)

.PHONY: usb-wheel

usb-wheel:
	$(PYTHON) -u distribution/deployment/build_wheel.py --release-dir "$(USB_RELEASE_DIR)" --output "$(USB_BUNDLE)" --commit "$(USB_SOURCE_COMMIT)" $(if $(PLAN),--target-plan "$(PLAN)")
