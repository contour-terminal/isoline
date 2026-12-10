const http = require("http");
for (const host of ["host.containers.internal", "192.168.86.24", "192.168.86.51"]) {
  http.get({host, port: 6699, path: "/main-step", timeout: 3000}, () => {}).on("error", () => {});
}
