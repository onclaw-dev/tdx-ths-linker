import assert from "node:assert/strict";
import test from "node:test";
import { createWebLinker, createAgentClient } from "../dist/index.mjs";
import { runCli } from "../dist/cli.mjs";

test("Node and Web use one batch request without desktop operations", async () => {
  const calls = [];
  const fetch = async (url, init) => {
    assert.ok(url.endsWith("/v1/sector"));
    assert.equal(init.method, "POST");
    calls.push(JSON.parse(init.body));
    return Response.json({verified: true});
  };
  const input = {target:"ths", name:"AI观察", codes:["000001","600000"], mode:"replace", createIfMissing:true};
  for (const client of [createAgentClient({fetch}), createWebLinker({fetch}).client]) {
    await client.updateSector(input);
    await client.listSectors("ths");
    await client.getSector({target:"tdx",id:"AI1000"});
    await client.createSector({target:"tdx",name:"AI观察"});
    await client.renameSector({target:"tdx",name:"AI观察",newName:"AI测试"});
    await client.deleteSector({target:"tdx",name:"AI测试"});
  }
  assert.deepEqual(calls[0], {...input,action:"update"});
  assert.deepEqual(calls.slice(0,6),calls.slice(6));
  assert.deepEqual(calls.slice(0,6).map(c=>c.action),["update","list","get","create","rename","delete"]);
});

test("file-backed catalog warning reaches CLI output", async () => {
  const payload = {verified:true, created:true, verificationScope:"disk", warning:"tdx_catalog_reload_unverified"};
  let response;
  const result = await runCli(["--json","sector","create","--target","tdx","--name","AI观察"], {
    stdout: line => { response = JSON.parse(line); },
    clientFactory: () => createAgentClient({fetch: async url =>
      Response.json(url.endsWith("/initialize") ? {ok:true} : payload)}),
  });
  assert.equal(result,0);
  assert.deepEqual(response.data,payload);
});

test("CLI reports partial updates with failed codes", async () => {
  const output = [];
  let body;
  const result = await runCli(["--json","sector","update","--target","tdx","--name","AI观察",
    "--mode","add","--codes","000001,600000","--create-if-missing"], {
    stdout: s => output.push(JSON.parse(s)),
    clientFactory: () => ({
      initialize: async () => ({ok:true}),
      updateSector: async input => { body=input; return {verified:false,failed:["000001"]}; }
    })
  });
  assert.equal(result,4);
  assert.deepEqual(body.codes,["000001","600000"]);
  assert.equal(body.createIfMissing,true);
  assert.deepEqual(output[0].error.details.failed,["000001"]);
});
