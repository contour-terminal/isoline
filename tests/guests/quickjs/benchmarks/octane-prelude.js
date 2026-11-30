/* What the Octane sources call (octane/base.js's BenchmarkSuite and Benchmark, reduced to what they record),
 * and alert() as a failure. octane-driver.js runs what they registered. */
var __suites = [];
function BenchmarkSuite(name, reference, benchmarks) { __suites.push({ name, benchmarks }); }
function Benchmark(name, doWarmup, doDeterministic, iterations, run, setup, tearDown) {
    this.name = name;
    this.run = run;
    this.setup = setup;
    this.tearDown = tearDown;
}
function alert(message) { throw new Error(message); }
