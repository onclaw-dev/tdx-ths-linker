#include <windows.h>
#include "sectors.h"
#include "ths_session.h"

#include <cstdlib>
using namespace sectors;
void Check(bool ok) {
  if (!ok) std::abort();
}
struct Fake : Provider {
  std::vector<Group> groups{{"1", "LKone"}, {"2", "personal"}};
  Codes members{"600001"};
  int writes = 0;
  bool partial = false;
  std::vector<Group> List() override { return groups; }
  Codes Read(const Group&) override { return members; }
  void Create(const std::string& name) override {
    ++writes;
    groups.push_back({"3", name});
    members.clear();
  }
  void Change(const Group&, const std::string& action, const std::string& name,
              const Codes& c) override {
    ++writes;
    if (action == "delete")
      groups.pop_back();
    else if (action == "rename")
      groups.back().name = name;
    else if (action == "add") {
      members.insert(*c.begin());
      if (partial) throw Error("interrupted");
      members.insert(c.begin(), c.end());
    } else
      for (auto& code : c) members.erase(code);
  }
};
void TestProtocols() {
  int stage = 0;
  auto ths = ThsProvider([&](const std::string& path, std::string body) {
    if (body.empty()) {
      Check(path.find("group/v1/query") == 0);
      return JsonObject::Parse(
          stage == 0
              ? LR"({"status_code":0,"data":{"version":"01","group_list":[{"id":"1_2","name":"LK观察","type":"0"},{"id":"8","name":"LK观察","type":0,"num":0,"content":""}]}})"
              : LR"({"status_code":0,"data":{"version":"02","group_list":[{"id":"8","name":"LK观察","type":0,"num":2,"content":"000001|600000,33|17"}]}})");
    }
    Check(path == "content/v1/add");
    Check(body ==
          (stage == 0
               ? "id=8&num=1&content=000001%2C33&from=sjcg_gphone&version=01"
               : "id=8&num=1&content=600000%2C17&from=sjcg_gphone&version=02"));
    ++stage;
    return JsonObject::Parse(LR"({"status_code":0,"data":{"version":"02"}})");
  });
  auto q = JsonObject::Parse(
      LR"({"target":"ths","action":"update","mode":"replace","name":"LK观察","codes":["000001","600000"]})");
  Check(Execute(*ths, q, "LK", true).GetNamedBoolean(L"verified") &&
        stage == 2);
}
void TestSessionLifecycle() {
  int status;
  auto call = [&](JsonObject request) {
    return JsonObject::Parse(to_hstring(Dispatch(to_string(request.Stringify()), status)));
  };
  auto state = JsonObject::Parse(LR"({"action":"authState","target":"ths"})");
  Check(Field(call(state), L"status") == "unconfigured");
  std::string binding;
  {
    // Expired ticket and future retry deadline keep the fixture offline.
    ths::Store store;
    store.Install({"123", "userid=123", 1}, "fixture", "secret", "QA", true, "password");
    store.record.retryAt = 4102444800LL;
    store.Save();
    binding = store.record.binding;
  }
  auto request = JsonObject::Parse(
      LR"({"action":"initialize","target":"ths","mode":"restore"})");
  auto restored = call(request);
  Check(Field(restored, L"status") == "unavailable" &&
        Field(restored, L"bindingId") == binding &&
        restored.GetNamedBoolean(L"passwordSaved") &&
        !restored.HasKey(L"password") && !restored.HasKey(L"cookie") &&
        !restored.HasKey(L"username") && !restored.HasKey(L"account"));
  Put(request, L"mode", "update");
  request.SetNamedValue(L"rememberPassword", JsonValue::CreateBooleanValue(false));
  Check(Field(call(request), L"error") == "ths_binding_required");
  Put(request, L"expectedBindingId", binding);
  auto forgotten = call(request);
  Check(Field(forgotten, L"status") == "login_required" &&
        !forgotten.GetNamedBoolean(L"passwordSaved") &&
        Field(forgotten, L"prefix") == "QA" && forgotten.GetNamedBoolean(L"writable"));
  request.Remove(L"rememberPassword");
  Put(request, L"prefix", "DEV");
  auto changed = call(request);
  Check(Field(changed, L"bindingId") != binding);
  request.Remove(L"prefix");
  Put(request, L"mode", "clear");
  Check(Field(call(request), L"error") == "ths_binding_changed");
  Put(request, L"expectedBindingId", Field(changed, L"bindingId"));
  Check(Field(call(request), L"status") == "unconfigured");
  Check(!call(state).GetNamedBoolean(L"configured"));
}
void TestTdxFiles();
int main() {
  winrt::init_apartment();
  TestProtocols();
  TestTdxFiles();
  TestSessionLifecycle();
  Check(ParseThsCodes(JsonObject::Parse(
            LR"({"num":4,"content":"111001|123001|588001|589001,19|35|20|20"})")) ==
        Codes({"111001", "123001", "588001", "589001"}));
  for (auto content : {"111001,35", "123001,19", "588001,17", "589001,33"}) {
    auto row = JsonObject::Parse(LR"({"num":1})");
    Put(row, L"content", content);
    try {
      ParseThsCodes(row);
      Check(false);
    } catch (const Error& error) {
      Check(std::string(error.what()) == "ths_unsupported_member");
    }
  }
  Check(ParseThsCodes(
            JsonObject::Parse(LR"({"num":2,"content":"600000|000001,17|33"})"))
            .size() == 2);
  try {
    ParseThsCodes(JsonObject::Parse(LR"({"num":3,"content":"600000,17"})"));
    Check(false);
  } catch (const Error&) {
  }
  int status;
  Dispatch("{}", status);
  Check(status == 400);
  Fake f;
  auto run = [&](std::string fields, bool write = true) {
    return Execute(
        f, JsonObject::Parse(to_hstring("{\"target\":\"tdx\"," + fields + "}")),
        "LK", write);
  };
  auto reject = [&](std::string fields, bool write = true) {
    int writes = f.writes;
    try {
      run(fields, write);
      Check(false);
    } catch (const Error&) {
    }
    Check(writes == f.writes);
  };
  Check(run(R"("action":"list")").GetNamedArray(L"sectors").Size() == 1);
  reject(R"("action":"delete","id":"2")");
  reject(R"("action":"delete","id":"1")", false);
  std::string replace =
      R"("action":"update","name":"LKone","mode":"replace","codes":)";
  reject(replace + "[]");
  reject(replace + "[600000]");
  reject(R"("action":"delete","name":"LKone","cookie":"forbidden")");
  reject(R"("action":"update","name":"LKone","mode":"clear","codes":[])");
  reject(replace + R"(["600000","00x001"])");
  f.groups.push_back({"4", "LKone"});
  reject(replace + R"(["600000"])");
  f.groups.pop_back();
  replace += R"(["000001","000001","600002"])";
  f.partial = true;
  Check(!run(replace).GetNamedBoolean(L"verified") &&
        f.members.count("600001"));
  f.partial = false;
  Check(run(replace).GetNamedBoolean(L"verified") && f.members.size() == 2);
  int writes = f.writes;
  Check(run(replace).GetNamedNumber(L"added") == 0 && writes == f.writes);
  Check(
      run(R"("action":"update","name":"LKnew","createIfMissing":true,"mode":"add","codes":["600002"])")
          .GetNamedBoolean(L"created"));
  run(R"("action":"rename","id":"3","newName":"LKtest")");
  run(R"("action":"update","id":"3","mode":"clear")");
  Check(f.members.empty());
  run(R"("action":"delete","id":"3")");
  Check(f.groups.size() == 2);
  for (int size : {10, 50, 100, 500, 1000, 1001}) {
    std::string batch =
        R"("action":"update","id":"1","mode":"replace","codes":[)";
    for (int i = 0; i < size; ++i) {
      if (i) batch += ",";
      batch += "\"" + std::to_string(600000 + i) + "\"";
    }
    batch += "]";
    if (size > 1000)
      reject(batch);
    else {
      auto out = run(batch);
      Check(out.GetNamedBoolean(L"verified") &&
            out.GetNamedNumber(L"total") == size);
    }
  }
  Check(Dispatch(R"({"target":"ths","action":"list"})", status) ==
        R"({"error":"ths_login_required"})");
  for (
      auto body :
      {R"({"target":"ths","action":"initialize","cookie":"userid=1","password":"bad"})",
       R"({"target":"ths","action":"initialize","username":"fake","password":"fake","rememberPassword":"true"})",
       R"({"target":"tdx","action":"initialize","cookie":"bad"})",
       R"({"target":"tdx","action":"initialize","mode":"replace"})",
       R"({"target":"tdx","action":"initialize","mode":"restore","path":""})",
       R"({"target":"ths","action":"initialize","mode":"update","rememberPassword":true})",
       R"({"target":"ths","action":"initialize","mode":"clear","cookie":"bad"})",
       R"({"target":"ths","action":"authState","username":"fake"})"}) {
    Check(Dispatch(body, status) == R"({"error":"invalid_sector_request"})");
  }
  Check(Dispatch(R"({"target":"tdx","action":"initialize","path":"relative"})",
                 status) == R"({"error":"tdx_home_invalid"})");
}
