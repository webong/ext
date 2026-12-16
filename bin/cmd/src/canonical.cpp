#include "canonical.hpp"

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

}  // namespace ext
