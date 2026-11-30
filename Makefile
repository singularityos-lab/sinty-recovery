FOUNDATION ?= foundation
FOUNDATIONC ?= foundationc

.PHONY: all build test check clean

all: build

build:
	$(FOUNDATION) build . -o atom-recovery
	$(FOUNDATION) build pind -o sinty-pind

test:
	$(FOUNDATION) test .

check:
	$(FOUNDATIONC) format --check .
	$(FOUNDATIONC) lint .
	cd pind && $(FOUNDATIONC) format --check . && $(FOUNDATIONC) lint .

clean:
	rm -f atom-recovery sinty-pind
