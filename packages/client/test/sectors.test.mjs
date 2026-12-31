import assert from "node:assert/strict";
import test from "node:test";
import { createWebLinker, createAgentClient } from "../dist/index.mjs";
import { runCli } from "../dist/cli.mjs";

test("managed THS binding is scoped to a client, explicit plans take priority", async () => {
  const calls = [];
  const fetch = async (_, init) => {
    const body = JSON.parse(init.body);
    calls.push(body);
    return Response.json(body.action === "list" ? { bindingId: "current", sectors: [] } : {});
  };
  for (const client of [createAgentClient({fetch}), createWebLinker({fetch}).client]) {
    await client.createSector({target:"ths", name:"AI1"});
    await client.listSectors("ths");
    await client.createSector({target:"ths", name:"AI2"});
    await client.deleteSector({target:"ths", id:"1", expectedBindingId:"original"});
    await client.deleteSector({target:"tdx", id:"1"});
    assert.deepEqual(calls.splice(0).map(c => c.expectedBindingId),
      [undefined,undefined,"current","original",undefined]);
  }
});

test("CLI forwards THS binding errors without initializing linkage", async () => {
  let output;
  const deps = {
    stdout: line => { output = JSON.parse(line); },
    clientFactory: () => ({
      deleteSector: async input => {
        assert.equal(input.expectedBindingId, "old");
        throw new Error("ths_binding_changed");
      }
    })
  };
  assert.equal(await runCli(["--json","sector","delete","--target","ths","--id","g",
    "--expected-binding-id","old"], deps), 6);
  assert.equal(output.error.code,"ths_binding_changed");
});

test("scope options and the initialized binding apply to the first write", async () => {
  for (const factory of [createAgentClient, opts => createWebLinker(opts).client]) {
    const calls = [];
    const client = factory({fetch: async (_, init) => {
      const body = JSON.parse(init.body);
      calls.push(body);
      const bindingId = body.cookie ? "cookie-session" : "password-session";
      return Response.json(body.action === "initialize" && body.target === "ths"
        ? { target: "ths", authenticated: true, bindingId } : {});
    }});
    for (const input of [
      {target: "ths", username: "fixture", password: "example", rememberPassword: true},
      {target: "tdx", path: "D:\\new_tdx"},
      {target: "ths", cookie: "userid=123"},
    ]) {
      const options = {...input, prefix: "QA", writable: true};
      const result = await client.initializeSector(options);
      await client.createSector({target: input.target, name: "QA1"});
      assert.deepEqual(calls.shift(), {...options, action: "initialize"});
      const write = calls.shift();
      assert.equal(write.action, "create");
      assert.equal(write.expectedBindingId, result.bindingId);
      if (input.target === "ths") assert.ok(result.bindingId);
    }
  }
});

test("sector authentication is independent on Web, Node and CLI", async () => {
  const calls = [];
  const fetch = async (url, init) => {
    assert.ok(url.endsWith("/v1/sector"));
    const body = JSON.parse(init.body);
    calls.push(body);
    return Response.json({target:body.target, authenticated:true});
  };
  for (const client of [createAgentClient({fetch}), createWebLinker({fetch}).client]) {
    const inputs = [
      {target:"tdx", path:""},
      {target:"ths", username:"fixture", password:"example", rememberPassword:false},
      {target:"ths", cookie:"userid=123"},
    ];
    for (const input of inputs) {
      assert.ok((await client.initializeSector(input)).authenticated);
      assert.deepEqual(calls.pop(), {...input, action:"initialize"});
      await client.getSectorAuthState(input.target);
      assert.deepEqual(calls.pop(), {target:input.target, action:"authState"});
    }
  }
  const deps = {clientFactory: () => createAgentClient({fetch}),
    readInput: async () => '{"cookie":"userid=123"}',
    stdout: line => assert.ok(!line.includes("userid"))};
  for (const action of ["initialize", "auth-state"])
    assert.equal(await runCli(["--json","sector",action,"--target","ths"], deps),0);
  assert.deepEqual(calls, [{action:"initialize",target:"ths",cookie:"userid=123"},
    {action:"authState",target:"ths"}]);
});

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
    clientFactory: () => createAgentClient({fetch: async () => Response.json(payload)}),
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
      updateSector: async input => { body=input; return {verified:false,failed:["000001"]}; }
    })
  });
  assert.equal(result,4);
  assert.deepEqual(body.codes,["000001","600000"]);
  assert.equal(body.createIfMissing,true);
  assert.deepEqual(output[0].error.details.failed,["000001"]);
});

test("initialize update targets the reviewed THS session without exposing a login", async () => {
  const client = createAgentClient({fetch: async (_, init) => {
    assert.deepEqual(JSON.parse(init.body), { action: "initialize", mode: "update", rememberPassword: false, target: "ths", expectedBindingId: "reviewed" });
    return Response.json({ target: "ths", passwordSaved: false });
  }});
  let output;
  assert.equal(await runCli(["--json", "sector", "initialize", "--target", "ths"],
    { readInput: async () => JSON.stringify({mode:"update", rememberPassword:false, expectedBindingId:"reviewed"}),
      stdout: line => { output = JSON.parse(line); }, clientFactory: () => client }), 0);
  assert.equal(output.data.passwordSaved, false);
});

test("restore, plan bindings and clear are scoped per target", async () => {
  const calls = [];
  const client = createAgentClient({fetch: async (_, init) => {
    const body = JSON.parse(init.body);
    calls.push(body);
    return Response.json(body.mode === "clear" ? {status:"unconfigured"} :
      {bindingId: body.action === "authState" ? "other" : body.target});
  }});
  for (const target of ["tdx","ths"]) await client.initializeSector({target, mode:"restore"});
  await client.getSectorAuthState("tdx");
  await client.renameSector({target:"tdx", id:"1", newName:"LK1"});
  await client.deleteSector({target:"tdx", id:"1", expectedBindingId:"original"});
  await client.initializeSector({target:"tdx", mode:"clear", expectedBindingId:"tdx"});
  await client.createSector({target:"tdx", name:"LK1"});
  await client.createSector({target:"ths", name:"LK1"});
  assert.deepEqual(calls[0], {action:"initialize",target:"tdx",mode:"restore"});
  assert.deepEqual(calls.slice(3).map(c => c.expectedBindingId), ["tdx","original","tdx",undefined,"ths"]);
});
