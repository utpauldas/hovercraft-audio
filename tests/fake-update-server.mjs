// Hovercraft Audio's tests: a stand-in for the Update server, on this computer only
// (the tests never reach the real one). Node, no packages.
//
//   node fake-update-server.mjs <dir>
//
// <dir>/answer.json   what POST /check answers (read again each time)
// <dir>/setup.exe     served at /files/setup.exe
// <dir>/port.txt      written: the port it listens on (127.0.0.1)
// <dir>/checks.txt    appended: the body of each POST /check, one a line
//
// GET /redirect/setup.exe   302 to /files/setup.exe (a redirect on the same host)
// GET /away/setup.exe       302 to https://evil.example/setup.exe (a host not trusted)
// GET /stall/setup.exe      sends the start of the file, then nothing for a minute
// GET /flaky/setup.exe      the first time cut off after the start of the file, whole from then on
// GET /broken/setup.exe     always cut off after the start of the file
import * as fs from "node:fs";
import * as http from "node:http";
import * as path from "node:path";

const dir = process.argv[2];
let flakyServed = 0;
const server = http.createServer((request, response) => {
  const url = request.url ?? "/";
  if (request.method === "POST" && url === "/check") {
    let body = "";
    request.on("data", (chunk) => {
      body += chunk;
      if (body.length > 10000) request.destroy();
    });
    request.on("end", () => {
      fs.appendFileSync(path.join(dir, "checks.txt"), body.replace(/\n/g, " ") + "\n");
      response.writeHead(200, { "content-type": "application/json" });
      response.end(fs.readFileSync(path.join(dir, "answer.json")));
    });
    return;
  }
  if (request.method === "GET" && url === "/files/setup.exe") {
    const data = fs.readFileSync(path.join(dir, "setup.exe"));
    response.writeHead(200, { "content-type": "application/octet-stream", "content-length": data.length });
    response.end(data);
    return;
  }
  if (request.method === "GET" && url === "/redirect/setup.exe") {
    response.writeHead(302, { location: "/files/setup.exe" });
    response.end();
    return;
  }
  if (request.method === "GET" && url === "/stall/setup.exe") {
    const data = fs.readFileSync(path.join(dir, "setup.exe"));
    response.writeHead(200, { "content-type": "application/octet-stream", "content-length": data.length });
    response.write(data.subarray(0, 1024));
    setTimeout(() => response.destroy(), 60000);
    return;
  }
  if (request.method === "GET" && (url === "/flaky/setup.exe" || url === "/broken/setup.exe")) {
    const data = fs.readFileSync(path.join(dir, "setup.exe"));
    fs.appendFileSync(path.join(dir, "downloads.txt"), url + "\n");
    if (url === "/flaky/setup.exe" && flakyServed++ > 0) {
      response.writeHead(200, { "content-type": "application/octet-stream", "content-length": data.length });
      response.end(data);
      return;
    }
    response.writeHead(200, { "content-type": "application/octet-stream", "content-length": data.length });
    response.write(data.subarray(0, 1024), () => setTimeout(() => response.destroy(), 100));
    return;
  }
  if (request.method === "GET" && url === "/away/setup.exe") {
    response.writeHead(302, { location: "https://evil.example/setup.exe" });
    response.end();
    return;
  }
  response.writeHead(404);
  response.end();
});
server.listen(0, "127.0.0.1", () => {
  fs.writeFileSync(path.join(dir, "port.txt"), String(server.address().port));
});
