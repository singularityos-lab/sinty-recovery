FOUNDATION ?= foundation
FOUNDATIONC ?= foundationc
OUT ?= build

.PHONY: all build test check clean

all: build

build:
	$(FOUNDATION) build . -o $(OUT)

test:
	$(FOUNDATION) test .

check:
	$(FOUNDATIONC) format --check atom-recovery && $(FOUNDATIONC) lint atom-recovery
	$(FOUNDATIONC) format --check sinty-pind && $(FOUNDATIONC) lint sinty-pind
	$(FOUNDATIONC) format --check sinty-recovery-ui && $(FOUNDATIONC) lint sinty-recovery-ui

clean:
	rm -rf $(OUT)
