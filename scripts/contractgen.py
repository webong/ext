#!/usr/bin/env python3
"""Generates a language binding from a capability contract.

A contract is a directory of data (tests/fixtures/<product>/<contract>/v<N>):

  contract.json   name, version, operations (request and result definitions) and error codes
  schema.json     JSON Schema 2020-12 with the definitions under "$defs"
  cases.json      the cases every implementation runs

The generator reads only the first two and writes types, never behaviour: the bounds stay
in the schema, which the implementation's tests check the cases against. The exception is a
contract that travels in ext.io/v1 envelopes ("envelope": "ext.io/v1", and a "verb" for each
operation): its binding also has the envelopes, which are the same for every contract, and
their checks. An operation with the verb "verify" says in "outcome" which field of its result
is the envelope's outcome, and what each value of that field is called there.

  scripts/contractgen.py go <contract-dir> --package <name> --out <file>
  scripts/contractgen.py go <contract-dir> --package <name> --out <file> --check

--check writes nothing and exits 1 when the file is not what the generator would write.
The schema subset it understands is the one pkg/ext-go/engine/plugin/validate/jsonschema
validates: objects with properties and required, arrays, strings (with enum, or format
"base64" for bytes), integers, numbers, booleans, maps (an object with an additionalProperties
schema), free-form values (json.RawMessage: an object without properties, or a schema without a
type) and local $ref. Only the types come from it: oneOf and the other assertions stay the schema's.
"""
import argparse
import json
import os
import re
import subprocess
import sys

INITIALISMS = {"cpu": "CPU", "gpu": "GPU", "npu": "NPU", "id": "ID", "url": "URL", "api": "API", "uri": "URI", "http": "HTTP"}


def words(name):
    return [w for w in re.findall(r"[A-Z]?[a-z0-9]+|[A-Z]+(?![a-z])", name) if w]


def pascal(name):
    out = []
    for w in re.split(r"[^A-Za-z0-9]+", name):
        for part in words(w):
            out.append(INITIALISMS.get(part.lower(), part[:1].upper() + part[1:]))
    return "".join(out)


class Fail(Exception):
    pass


def ref_name(node):
    return node["$ref"].rsplit("/", 1)[-1]


def go_type(node, where):
    if "$ref" in node:
        return pascal(ref_name(node))
    t = node.get("type")
    if t is None and not set(node) - {"description"}:
        return "json.RawMessage"
    if t == "string":
        return "[]byte" if node.get("format") == "base64" else "string"
    if t == "boolean":
        return "bool"
    if t == "integer":
        maximum = node.get("maximum")
        return "int" if maximum is not None and maximum <= 2**31 - 1 else "int64"
    if t == "number":
        return "float64"
    if t == "array":
        return "[]" + go_type(node["items"], where + "[]")
    if t == "object" and "properties" not in node and isinstance(node.get("additionalProperties"), dict):
        return "map[string]" + go_type(node["additionalProperties"], where + "{}")
    if t == "object" and "properties" not in node:
        return "json.RawMessage"
    raise Fail("%s: unsupported schema %s" % (where, json.dumps(node)[:80]))


def comment(text, indent=""):
    if not text:
        return ""
    return "".join("%s// %s\n" % (indent, line) for line in text.strip().splitlines())


def doc(name, text):
    """A Go doc comment: the name, a colon and the description."""
    return comment("%s: %s" % (name, text)) if text else ""


def emit_enum(name, node, out):
    out.append(comment(("%s: %s" % (name, node["description"])) if node.get("description") else "%s is one of the values below." % name))
    out.append("type %s string\n\nconst (\n" % name)
    for value in node["enum"]:
        out.append('\t%s%s %s = "%s"\n' % (name, pascal(value), name, value))
    out.append(")\n\n")


def emit_struct(name, node, defs, out):
    required = set(node.get("required", []))
    out.append(doc(name, node.get("description")))
    out.append("type %s struct {\n" % name)
    for prop, schema in node["properties"].items():
        kind = go_type(schema, "%s.%s" % (name, prop))
        tag = prop
        if prop not in required:
            target = defs.get(ref_name(schema)) if "$ref" in schema else None
            if target is not None and target.get("type") == "object":
                tag += ",omitzero"
            elif schema.get("type") == "integer" and schema.get("minimum", 0) >= 1:
                # Zero is not a value of this field, so absent and present stay apart.
                kind = "*" + kind
                tag += ",omitempty"
            elif schema.get("type") == "number":
                # Zero is a value of its own (a temperature), which omitempty would drop.
                kind = "*" + kind
                tag += ",omitempty"
            else:
                tag += ",omitempty"
        if schema.get("description"):
            out.append(comment(schema["description"], "\t"))
        out.append('\t%s %s `json:"%s"`\n' % (pascal(prop), kind, tag))
    out.append("}\n\n")


ENVELOPE = """// Protocol names the contract in an envelope and in a package's entrypoint.
const Protocol = ContractName + "/" + ContractVersion

// EnvelopeVersion is the apiVersion of an envelope.
const EnvelopeVersion = "ext.io/v1"

// ErrEnvelope reports an envelope that is not one of the operation's.
var ErrEnvelope = errors.New("invalid ext.io/v1 envelope")

// Verb is the verb of an operation's envelopes.
func Verb(operation string) string {
	switch operation {
%(verbs)s	}
	return ""
}

// RequestEnvelope is an operation's request as it travels. To execute takes a claim,
// the host's ID of the work; to verify may have one; to observe or prepare has none.
type RequestEnvelope[Data any] struct {
	APIVersion string `json:"apiVersion"`
	Kind       string `json:"kind"`
	Verb       string `json:"verb"`
	Capability string `json:"capability"`
	Claim      string `json:"claim,omitempty"`
	Data       *Data  `json:"data"`
}

// NewRequest puts an operation's request in its envelope. A request that only
// observes or prepares leaves the claim out.
func NewRequest[Data any](operation, claim string, data Data) RequestEnvelope[Data] {
	verb := Verb(operation)
	if verb == "observe" || verb == "prepare" {
		claim = ""
	}
	return RequestEnvelope[Data]{APIVersion: EnvelopeVersion, Kind: "request", Verb: verb, Capability: Protocol, Claim: claim, Data: &data}
}

// Open returns the data of a request for the operation.
func (r RequestEnvelope[Data]) Open(operation string) (data Data, err error) {
	verb := Verb(operation)
	switch {
	case r.APIVersion != EnvelopeVersion || r.Kind != "request" || verb == "" || r.Verb != verb || r.Data == nil:
		return data, fmt.Errorf("%%w: not a request for %%q", ErrEnvelope, operation)
	case r.Capability != Protocol:
		return data, fmt.Errorf("%%w: capability %%q is not %%s", ErrEnvelope, r.Capability, Protocol)
	case verb == "execute" && r.Claim == "" || (verb == "observe" || verb == "prepare") && r.Claim != "" || len(r.Claim) > 1024 || strings.ContainsFunc(r.Claim, func(c rune) bool { return c < 0x20 || c == 0x7f }):
		return data, fmt.Errorf("%%w: claim", ErrEnvelope)
	}
	return *r.Data, nil
}

// ResponseEnvelope is an operation's result as it travels. A failed operation has
// none: it fails with a code of the contract.
type ResponseEnvelope[Data any] struct {
	APIVersion string `json:"apiVersion"`
	Kind       string `json:"kind"`
	Verb       string `json:"verb"`
	Outcome    string `json:"outcome"`
	Data       *Data  `json:"data"`
}

// NewResponse puts an operation's result in its envelope.
func NewResponse[Data any](operation string, data Data) ResponseEnvelope[Data] {
	return ResponseEnvelope[Data]{APIVersion: EnvelopeVersion, Kind: "response", Verb: Verb(operation), Outcome: %(new)s, Data: &data}
}

// Open returns the data of a result of the operation.
func (r ResponseEnvelope[Data]) Open(operation string) (data Data, err error) {
	if verb := Verb(operation); r.APIVersion != EnvelopeVersion || r.Kind != "response" || verb == "" || r.Verb != verb || r.Data == nil || r.Outcome != %(read)s {
		return data, fmt.Errorf("%%w: not a result of %%q", ErrEnvelope, operation)
	}
	return *r.Data, nil
}

"""


OUTCOME = """// outcome is the outcome of an envelope with this result. It is never one the
// result itself does not say.
func outcome(data any) string {
	if judged, ok := data.(interface{ Outcome() string }); ok {
		return judged.Outcome()
	}
	return "ok"
}

"""


def emit_outcome(op, defs, out):
    field, values = op["outcome"]["field"], op["outcome"]["values"]
    kind = ref_name(defs[op["result"]]["properties"][field])
    if sorted(values) != sorted(defs[kind]["enum"]) or field not in defs[op["result"]].get("required", []):
        raise Fail("%s: the outcome needs a value for every %s, which the result requires" % (op["name"], kind))
    bad = set(values.values()) - {"satisfied", "not_satisfied", "pass", "fail", "unsupported", "unknown"}
    if bad:
        raise Fail("%s: %s is no outcome of verify" % (op["name"], ", ".join(sorted(bad))))
    name = pascal(op["result"])
    out.append("// Outcome is the outcome of the result's envelope, empty when the result has none.\n")
    out.append("func (r %s) Outcome() string {\n\tswitch r.%s {\n" % (name, pascal(field)))
    for value, result in values.items():
        out.append("\tcase %s:\n\t\treturn %s\n" % (json.dumps(value), json.dumps(result)))
    out.append('\t}\n\treturn ""\n}\n\n')


def emit_envelope(contract, defs, out):
    if contract["envelope"] != "ext.io/v1":
        raise Fail("unsupported envelope %s" % contract["envelope"])
    verbs, judged = {}, []
    for op in contract["operations"]:
        if op.get("verb") not in ("observe", "prepare", "execute", "verify"):
            raise Fail("%s: an operation in an envelope needs a verb" % op["name"])
        for name in (op["request"], op["result"]):
            if defs[name].get("type") != "object":
                raise Fail("%s: an envelope's data is an object, %s is not" % (op["name"], name))
        verbs.setdefault(op["verb"], []).append("Operation" + pascal(op["name"]))
        if ("outcome" in op) != (op["verb"] == "verify"):
            raise Fail("%s: an operation that verifies, and no other, says what its outcome is" % op["name"])
        if "outcome" in op:
            judged.append(op)
    out.append(ENVELOPE % {
        "verbs": "".join('\tcase %s:\n\t\treturn "%s"\n' % (", ".join(names), verb) for verb, names in verbs.items()),
        "new": "outcome(data)" if judged else '"ok"',
        "read": "outcome(*r.Data)" if judged else '"ok"',
    })
    if judged:
        out.append(OUTCOME)
    for op in judged:
        emit_outcome(op, defs, out)


def generate(directory, package, source):
    with open(os.path.join(directory, "contract.json")) as f:
        contract = json.load(f)
    with open(os.path.join(directory, contract["schema"])) as f:
        defs = json.load(f)["$defs"]
    out = ["// Code generated by scripts/contractgen.py from %s; DO NOT EDIT.\n\n" % source]
    out.append(comment("Package %s is the Go binding of %s/%s." % (package, contract["contract"], contract["version"])))
    out.append("package %s\n\n" % package)
    out.append("const (\n\tContractName = %s\n\tContractVersion = %s\n)\n\n" % (json.dumps(contract["contract"]), json.dumps(contract["version"])))
    out.append("// The operations of the contract.\nconst (\n")
    for op in contract["operations"]:
        out.append("\tOperation%s = %s\n" % (pascal(op["name"]), json.dumps(op["name"])))
    out.append(")\n\n// The codes an operation fails with.\nconst (\n")
    for code in contract["errors"]:
        out.append("\tCode%s = %s\n" % (pascal(code), json.dumps(code)))
    out.append(")\n\n")
    if "envelope" in contract:
        emit_envelope(contract, defs, out)
    for name, node in defs.items():
        go_name = pascal(name)
        if node.get("type") == "string" and "enum" in node:
            emit_enum(go_name, node, out)
        elif node.get("type") == "object" and "properties" in node:
            emit_struct(go_name, node, defs, out)
        elif node.get("type") == "array":
            out.append(doc(go_name, node.get("description")))
            out.append("type %s %s\n\n" % (go_name, go_type(node, name)))
        else:
            raise Fail("%s: unsupported definition" % name)
    text = "".join(out)
    imports = [name for name, used in (("encoding/json", "json.RawMessage"), ("errors", "errors."), ("fmt", "fmt."), ("strings", "strings.")) if used in text]
    if len(imports) == 1:
        text = text.replace("package %s\n\n" % package, 'package %s\n\nimport "%s"\n\n' % (package, imports[0]), 1)
    elif imports:
        text = text.replace("package %s\n\n" % package, "package %s\n\nimport (\n%s)\n\n" % (package, "".join('\t"%s"\n' % name for name in imports)), 1)
    return text


def gofmt(text):
    try:
        proc = subprocess.run(["gofmt"], input=text.encode(), capture_output=True, check=True)
    except FileNotFoundError:
        raise Fail("gofmt is required")
    except subprocess.CalledProcessError as e:
        raise Fail("gofmt: " + e.stderr.decode())
    return proc.stdout.decode()


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("language", choices=["go"])
    p.add_argument("contract")
    p.add_argument("--package", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--check", action="store_true")
    a = p.parse_args()
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    # The path is named in the generated header, the same on every system.
    source = os.path.relpath(os.path.abspath(a.contract), root).replace(os.sep, "/")
    try:
        text = gofmt(generate(a.contract, a.package, source))
    except Fail as e:
        print("contractgen: %s" % e, file=sys.stderr)
        return 2
    if a.check:
        try:
            current = open(a.out).read()
        except FileNotFoundError:
            current = None
        if current != text:
            print("contractgen: %s is not what the contract generates; run scripts/contractgen.py" % a.out, file=sys.stderr)
            return 1
        return 0
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w", newline="\n") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
