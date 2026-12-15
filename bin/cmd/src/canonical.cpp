#include "canonical.hpp"

#include <algorithm>

namespace ext {

namespace {

Json identity_wire(const Json& id) {
  Json out = Json::object();
  out.set("id", id["id"].str()).set("revision", id["revision"].str());
  if (!id["version"].str().empty()) out.set("version", id["version"].str());
  return out;
}

Json contract_ref(const Json& c) {
  Json out = Json::object();
  out.set("name", c["name"].str()).set("version", c["version"].str());
  return out;
}

Json map_array(const Json& list, Json (*one)(const Json&)) {
  Json out = Json::array();
  if (list.is_array()) {
    for (const Json& item : list.as_array()) out.push(one(item));
  }
  return out;
}

Json artifact_wire(const Json& a) {
  Json out = Json::object();
  out.set("name", a["name"].str()).set("path", a["path"].str());
  if (!a["kind"].str().empty()) out.set("kind", a["kind"].str());
  out.set("sha256", a["sha256"].str());
  if (!a["os"].str().empty()) out.set("os", a["os"].str());
  if (!a["arch"].str().empty()) out.set("arch", a["arch"].str());
  return out;
}

Json entrypoint_wire(const Json& e) {
  Json out = Json::object();
  out.set("name", e["name"].str()).set("runtime", e["runtime"].str()).set("artifact", e["artifact"].str());
  out.set("protocols", e["protocols"].is_array() ? e["protocols"] : Json::array());
  return out;
}

Json dependency_wire(const Json& d) {
  Json out = Json::object();
  if (!d["os"].str().empty()) out.set("os", d["os"].str());
  if (!d["arch"].str().empty()) out.set("arch", d["arch"].str());
  if (!d["provider"].str().empty()) out.set("provider", d["provider"].str());
  out.set("contract", contract_ref(d["contract"])).set("operation", d["operation"].str());
  if (d["identity"].is_object()) out.set("identity", identity_wire(d["identity"]));
  return out;
}

Json asset_wire(const Json& a) {
  Json out = Json::object();
  out.set("artifact", a["artifact"].str()).set("kind", a["kind"].str());
  if (!a["locale"].str().empty()) out.set("locale", a["locale"].str());
  return out;
}

Json shared_wire(const Json& s) {
  Json out = Json::object();
  out.set("name", s["name"].str()).set("versions", s["versions"].is_array() ? s["versions"] : Json::array());
  return out;
}

Json payload_wire(const Json& p) {
  Json out = Json::object();
  out.set("contract", contract_ref(p["contract"])).set("operation", p["operation"].str());
  if (p["input"].is_object()) out.set("input", p["input"]);
  if (p["output"].is_object()) out.set("output", p["output"]);
  return out;
}

}  // namespace

Json contracts_wire(const Json& contracts) {
  Json out = Json::array();
  for (const Json& c : contracts.is_array() ? contracts.as_array() : Json::Array{}) {
    Json contract = contract_ref(c);
    Json operations = Json::array();
    for (const Json& op : c["operations"].is_array() ? c["operations"].as_array() : Json::Array{}) {
      Json o = Json::object();
      o.set("name", op["name"]);
      if (!op["surface"].str().empty()) o.set("surface", op["surface"]);
      if (op["progress"].is_bool() && op["progress"].as_bool()) o.set("progress", true);
      operations.push(o);
    }
    contract.set("operations", operations);
    out.push(contract);
  }
  return out;
}

Json descriptor_wire(const Json& d) {
  Json out = Json::object();
  out.set("apiVersion", d["apiVersion"]).set("identity", identity_wire(d["identity"])).set("contracts", contracts_wire(d["contracts"]));
  if (d["reverse"].is_array() && !d["reverse"].as_array().empty()) out.set("reverse", contracts_wire(d["reverse"]));
  return out;
}

Json manifest_wire(const Json& m) {
  Json out = Json::object();
  out.set("apiVersion", m["apiVersion"].str());
  if (!m["license"].str().empty()) out.set("license", m["license"].str());
  out.set("artifacts", map_array(m["artifacts"], artifact_wire));
  if (m["entrypoints"].is_array() && !m["entrypoints"].as_array().empty()) {
    out.set("entrypoints", map_array(m["entrypoints"], entrypoint_wire));
  }
  if (m["requires"].is_array() && !m["requires"].as_array().empty()) {
    out.set("requires", map_array(m["requires"], dependency_wire));
  }
  if (m["configuration"].is_object()) out.set("configuration", m["configuration"]);
  if (m["payloads"].is_array() && !m["payloads"].as_array().empty()) {
    out.set("payloads", map_array(m["payloads"], payload_wire));
  }
  if (m["assets"].is_array() && !m["assets"].as_array().empty()) out.set("assets", map_array(m["assets"], asset_wire));
  if (m["sharedDependencies"].is_array() && !m["sharedDependencies"].as_array().empty()) {
    out.set("sharedDependencies", map_array(m["sharedDependencies"], shared_wire));
  }
  if (m["metadata"].is_object() && !m["metadata"].as_object().empty()) {
    Json::Object sorted = m["metadata"].as_object();
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    out.set("metadata", Json(std::move(sorted)));
  }
  out.set("kind", "package").set("identity", identity_wire(m["identity"])).set("contracts", contracts_wire(m["contracts"]));
  if (m["reverse"].is_array() && !m["reverse"].as_array().empty()) out.set("reverse", contracts_wire(m["reverse"]));
  return out;
}

}  // namespace ext
