TEST_TIMEOUT ?= 300

# Starts the Redis test database listening only on a Unix socket below /tmp
GRID_TEST_REDIS ?= smartmet-grid-test-redis

all:

test: start-valkey-db
	if $(MAKE) test-impl; then ok=true; else ok=false; fi; $(MAKE) stop-valkey-db; $$ok

clean:
	rm -rf failures
	-$(GRID_TEST_REDIS) stop
	rm -rf cnf/grid

test-impl:
	@rm -rf failures
	$(TEST_RUNNER) smartmet-plugin-test \
		--handler /csection \
		--reactor-config cnf/reactor.conf \
		--failures-dir failures \
		--timeout $(TEST_TIMEOUT)

start-valkey-db:
	$(GRID_TEST_REDIS) start

stop-valkey-db:
	$(GRID_TEST_REDIS) stop

.PHONY: test test-impl start-valkey-db stop-valkey-db
