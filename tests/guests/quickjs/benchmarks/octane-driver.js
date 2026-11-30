/* Runs every registered benchmark ITERATIONS times (the guest's global: run()'s argument), between its
 * setup and its teardown, and prints that it completed: a benchmark checks its own result and throws. */
for (const suite of __suites) {
    for (const b of suite.benchmarks) {
        if (b.setup) b.setup();
        for (let i = 0; i < ITERATIONS; ++i) b.run();
        if (b.tearDown) b.tearDown();
        print(b.name, "x" + ITERATIONS, "ok");
    }
}
