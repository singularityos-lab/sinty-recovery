FOUNDATION ?= foundation
FOUNDATIONC ?= foundationc

.PHONY: all build test check clean

all: build

build:
	$(FOUNDATION) build . -o atom-recovery
	$(FOUNDATION) build pind -o sinty-pind
	$(FOUNDATION) build ui/cairo -o sinty-recovery-ui

test:
	$(FOUNDATION) test .
	$(FOUNDATION) test ui/cairo

check:
	$(FOUNDATIONC) format --check .
	$(FOUNDATIONC) lint .
	cd pind && $(FOUNDATIONC) format --check . && $(FOUNDATIONC) lint .
	cd ui/cairo && $(FOUNDATIONC) format --check . && $(FOUNDATIONC) lint .

clean:
	rm -f atom-recovery sinty-pind sinty-recovery-ui
