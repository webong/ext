//! The shared cases every implementation runs (lib/pledge/testdata/v1/stream-cases.json), then what
//! they leave to the binding, all over a served connection.
use super::*;
use crate::addon::{serve_with, Identity, Mode};
use std::{
    io::{self, BufRead, BufReader, Read, Write},
    sync::mpsc,
};

struct Pipe(mpsc::Receiver<Vec<u8>>, Vec<u8>);
impl Read for Pipe {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if self.1.is_empty() {
            self.1 = self.0.recv().unwrap_or_default(); // empty at the end of input
        }
        let n = self.1.len().min(out.len());
        out[..n].copy_from_slice(&self.1[..n]);
        self.1.drain(..n);
        Ok(n)
    }
}
struct Sink(mpsc::Sender<Vec<u8>>);
impl Write for Sink {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        let _ = self.0.send(b.to_vec());
        Ok(b.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

/// A host on one served connection, and the signals it was sent.
struct Host {
    streams: EventStreams,
    scope: Arc<Mutex<String>>,
    input: Option<mpsc::Sender<Vec<u8>>>,
    output: BufReader<Pipe>,
    signals: Vec<Value>,
    serving: Option<thread::JoinHandle<Result<()>>>,
}
impl Host {
    fn new<W>(
        options: EventStreamOptions,
        open: impl Fn(Value) -> Result<W> + Send + Sync + 'static,
    ) -> Self
    where
        W: FnOnce(EventStream) -> WorkResult + Send + 'static,
    {
        Self::in_mode(options, Mode::Threaded, open)
    }
    fn in_mode<W>(
        mut options: EventStreamOptions,
        mode: Mode,
        open: impl Fn(Value) -> Result<W> + Send + Sync + 'static,
    ) -> Self
    where
        W: FnOnce(EventStream) -> WorkResult + Send + 'static,
    {
        let scope = Arc::new(Mutex::new("host".to_owned()));
        let current = scope.clone();
        options.scope = Some(Arc::new(move |_, _| Ok(lock(&current).clone())));
        let streams = EventStreams::new(options, open).unwrap();
        let mut registry = Registry::new(Identity {
            id: "p".into(),
            revision: "1".into(),
            version: String::new(),
        })
        .unwrap();
        streams.register(&mut registry).unwrap();
        let guest = registry.guest(Arc::new(|_| Ok(()))).unwrap();
        let (input, from_host) = mpsc::channel();
        let (to_host, output) = mpsc::channel();
        let serving = thread::spawn(move || {
            let input = BufReader::new(Pipe(from_host, Vec::new()));
            serve_with(&guest, input, Sink(to_host), mode)
        });
        let mut host = Self {
            streams,
            scope,
            input: Some(input),
            output: BufReader::new(Pipe(output, Vec::new())),
            signals: Vec::new(),
            serving: Some(serving),
        };
        host.send(json!({"id": "hello", "operation": "session.hello"}));
        let hello = host.receive();
        assert_eq!(
            hello["payload"]["reverse"],
            json!([{"name": "ext.stream.signal", "version": "v2", "operations": [{"name": "ready"}]}])
        );
        host
    }
    fn send(&self, mut frame: Value) {
        frame["apiVersion"] = "ext.io.pc/v1".into();
        if frame.get("frame").is_none() {
            frame["deadline"] = "2099-01-01T00:00:00Z".into();
        }
        let line = format!("{frame}\n").into_bytes();
        self.input.as_ref().unwrap().send(line).unwrap();
    }
    fn receive(&mut self) -> Value {
        let mut line = String::new();
        self.output.read_line(&mut line).unwrap();
        serde_json::from_str(&line).unwrap()
    }
    /// Takes one signal, answering it.
    fn signal(&mut self, frame: Value) {
        assert_eq!(
            (&frame["operation"], &frame["contract"], frame.get("parent")),
            (
                &json!("ready"),
                &json!({"name": "ext.stream.signal", "version": "v2"}),
                None
            )
        );
        self.send(json!({"frame": "reverse_response", "id": frame["id"], "payload": {}}));
        self.signals.push(frame);
    }
    fn call(&mut self, operation: &str, payload: Value) -> std::result::Result<Value, String> {
        self.send(json!({
            "id": "1", "plugin": {"id": "p", "revision": "1"},
            "contract": {"name": "ext.stream", "version": "v2"},
            "operation": operation, "payload": payload,
        }));
        loop {
            let mut frame = self.receive();
            if frame.get("frame").is_some() {
                self.signal(frame);
            } else if frame.get("error").is_some() {
                return Err(frame["error"]["code"].as_str().unwrap().to_owned());
            } else {
                return Ok(frame["payload"].take());
            }
        }
    }
    fn open(&mut self, parameters: Value) -> String {
        let answer = self.call("open", json!({ "parameters": parameters }));
        answer.unwrap()["id"].as_str().unwrap().to_owned()
    }
    fn read(&mut self, id: &str, after: u64, ack: u64) -> std::result::Result<Value, String> {
        let wanted = json!({"id": id, "after": after, "ack": ack, "limit": 256, "wait_ms": 1000});
        self.call("read", wanted)
    }
    /// Reads until something is new or the stream has ended.
    fn next(&mut self, id: &str, after: u64) -> Value {
        loop {
            let batch = self.read(id, after, after).unwrap();
            if batch["items"] != json!([]) || batch["state"] != "running" {
                return batch;
            }
        }
    }
    /// Waits until only `count` threads still work.
    fn working(&self, count: usize) {
        let mut working = lock(&self.streams.0.working.0);
        while *working != count {
            working = wait(&self.streams.0.working.1, working, None).unwrap();
        }
    }
    /// The signals sent so far: a call's answer comes after every frame written before it.
    fn ready(&mut self) -> usize {
        self.call("close", json!({"id": "no-such-stream"})).unwrap();
        std::mem::take(&mut self.signals).len()
    }
}
impl Drop for Host {
    fn drop(&mut self) {
        self.input = None;
        let served = self.serving.take().unwrap().join();
        if !thread::panicking() {
            served.unwrap().unwrap();
            assert!(self.streams.close(Duration::from_secs(10)));
        }
    }
}

type Ending = mpsc::Sender<WorkResult>;

#[test]
fn the_shared_cases() {
    let path = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../lib/pledge/testdata/v1/stream-cases.json"
    );
    let Ok(cases) = std::fs::read(path) else {
        eprintln!("skipped: needs the repository's {path}");
        return;
    };
    let cases: Value = serde_json::from_slice(&cases).unwrap();
    let cases = cases["cases"].as_array().unwrap();
    assert!(!cases.is_empty());
    for case in cases {
        let bound = |name: &str, absent: usize| {
            let given = case["options"].get(name);
            given.map_or(absent, |v| v.as_u64().unwrap() as usize)
        };
        let lifetime = case["options"]["lifetime"].as_str().unwrap_or("session");
        let options = EventStreamOptions {
            capacity: bound("capacity", 8),
            max_items: bound("max_items", 1024),
            max_inputs: bound("max_inputs", 64),
            max_bytes: bound("max_bytes", 4 << 20),
            lifetime: lifetime.into(),
            scope: None,
        };
        let (opened, works) = mpsc::channel::<(EventStream, Ending)>();
        let opened = Mutex::new(opened);
        let mut host = Host::new(options, move |_| {
            let opened = lock(&opened).clone();
            Ok(move |stream: EventStream| {
                let (end, ended) = mpsc::channel();
                opened.send((stream, end)).unwrap();
                ended.recv().unwrap()
            })
        });
        let mut ids = HashMap::new();
        let mut driven: HashMap<String, (EventStream, Option<Ending>)> = HashMap::new();
        for (i, step) in case["steps"].as_array().unwrap().iter().enumerate() {
            let at = format!("{}, step {i}: {step}", case["name"]);
            let to = step["stream"].as_str().unwrap_or("");
            let now = Duration::ZERO;
            if let Some(operation) = step["call"].as_str() {
                let mut payload = step["payload"].clone();
                if let Some(id) = payload["id"].as_str().and_then(|id| ids.get(id)) {
                    payload["id"] = Value::String(String::clone(id));
                }
                *lock(&host.scope) = step["scope"].as_str().unwrap_or("host").to_owned();
                let answer = host.call(operation, payload);
                *lock(&host.scope) = "host".to_owned();
                let mut answer = match answer {
                    Ok(answer) => answer,
                    Err(code) => {
                        assert_eq!(step["error"], code, "{at}");
                        continue;
                    }
                };
                if operation == "open" {
                    let name = step["as"].as_str();
                    let id = answer.as_object_mut().unwrap().remove("id").unwrap();
                    ids.insert(
                        format!("${}", name.unwrap_or("id")),
                        id.as_str().unwrap().into(),
                    );
                    let (stream, end) = works.recv().unwrap();
                    driven.insert(name.unwrap_or("").into(), (stream, Some(end)));
                }
                assert_eq!(Some(&answer), step.get("response"), "{at}");
            } else if let Some(value) = step.get("write") {
                let expected = if step["full"] == true {
                    Err(StreamError::Full)
                } else if step["closed"] == true {
                    Err(StreamError::Closed)
                } else {
                    Ok(())
                };
                assert_eq!(driven[to].0.write_timeout(value, now), expected, "{at}");
            } else if let Some(error) = step.get("finish") {
                let result = if error.is_object() {
                    Err(Error::Remote(wire::typed(error.clone()).unwrap()).into())
                } else {
                    Ok(())
                };
                let before = *lock(&host.streams.0.working.0);
                driven
                    .get_mut(to)
                    .unwrap()
                    .1
                    .take()
                    .unwrap()
                    .send(result)
                    .unwrap();
                host.working(before - 1);
            } else if let Some(value) = step.get("input") {
                assert_eq!(driven[to].0.input_timeout(now).as_ref(), Ok(value), "{at}");
            } else if step.get("input_empty").is_some() {
                assert_eq!(
                    driven[to].0.input_timeout(now),
                    Err(StreamError::Empty),
                    "{at}"
                );
            } else if let Some(stopping) = step.get("stopping") {
                assert_eq!(driven[to].0.is_stopping(), *stopping, "{at}");
            } else if let Some(ready) = step.get("ready") {
                assert_eq!(host.ready() as u64, ready.as_u64().unwrap(), "{at}");
            } else {
                panic!("an unknown {at}");
            }
        }
        for (_, end) in driven.into_values() {
            let _ = end.map(|end| end.send(Ok(())));
        }
    }
}

#[test]
fn a_writer_waits_for_the_host() {
    let written = Arc::new(Mutex::new(0u64));
    let at = written.clone();
    let options = EventStreamOptions {
        max_items: 10,
        ..Default::default()
    };
    let mut host = Host::new(options, move |count| {
        let at = at.clone();
        Ok(move |stream: EventStream| {
            for n in 1..=count.as_u64().unwrap() {
                stream.write(n)?;
                *lock(&at) = n;
            }
            Ok(())
        })
    });
    let id = host.open(json!(2000));
    let mut seen = 0;
    loop {
        let batch = host.next(&id, seen);
        for item in batch["items"].as_array().unwrap() {
            seen += 1;
            assert_eq!(*item, json!({"seq": seen, "value": seen}));
        }
        assert!(*lock(&written) <= seen + 10, "the work ran ahead");
        if batch["state"] != "running" {
            assert_eq!((seen, &batch["state"]), (2000, &json!("done")));
            break;
        }
    }
}

#[test]
fn a_stop_and_a_close() {
    let log = Arc::new(Mutex::new(Vec::new()));
    let entries = log.clone();
    let mut host = Host::new(EventStreamOptions::default(), move |_| {
        let log = entries.clone();
        Ok(move |stream: EventStream| {
            let hook = log.clone();
            stream.on_stop(move || lock(&hook).push("stopping"));
            while let Ok(value) = stream.input() {
                stream.write(value)?;
            }
            let said = stream.write("bye").is_ok();
            lock(&log).push(if said { "written" } else { "closed" });
            Err(stream.input().unwrap_err().into())
        })
    });
    // The hook runs on the thread that serves the host, beside the work it wakes: in either order.
    let logged = || {
        let mut entries = std::mem::take(&mut *lock(&log));
        entries.sort_unstable();
        entries
    };
    let id = host.open(json!(null));
    host.call("send", json!({"id": id, "input": 1, "value": "x"}))
        .unwrap();
    assert_eq!(
        host.next(&id, 0),
        json!({"items": [{"seq": 1, "value": "x"}], "state": "running"})
    );
    host.call("stop", json!({"id": id})).unwrap();
    assert_eq!(
        host.next(&id, 1)["items"],
        json!([{"seq": 2, "value": "bye"}])
    );
    assert_eq!(host.next(&id, 2), json!({"items": [], "state": "stopped"}));
    assert_eq!(logged(), ["stopping", "written"]);

    let id = host.open(json!(null));
    host.call("send", json!({"id": id, "input": 1, "value": 1}))
        .unwrap();
    host.next(&id, 0); // the work has set its hook
    host.call("close", json!({"id": id})).unwrap();
    assert_eq!(host.read(&id, 0, 0), Err("not_found".into()));
    host.working(0);
    assert_eq!(logged(), ["closed", "stopping"]);

    host.open(json!(null));
    assert!(host.streams.close(Duration::from_secs(10)));
    assert!(lock(&log).contains(&"closed"));
    let refused = host.call("open", json!({"parameters": null}));
    assert_eq!(refused, Err("closed".into()));
}

#[test]
fn what_the_host_sees_of_a_failure() {
    let remote = |code: &str| {
        Error::Remote(RemoteError {
            code: code.into(),
            message: "it broke".into(),
            retry_after_milliseconds: 0,
        })
    };
    let mut host = Host::new(EventStreamOptions::default(), move |how| {
        if how == "refuse" {
            return Err(remote("no_file"));
        }
        Ok(move |_: EventStream| match how.as_str().unwrap() {
            "panic" => std::panic::resume_unwind(Box::new("password is hunter2")),
            "private" => Err("password is hunter2".into()),
            "unfit" => Err(remote("not an identifier").into()),
            _ => Err(remote("exit_1").into()),
        })
    });
    for (how, code, message) in [
        ("panic", "failed", "the stream's work failed"),
        ("private", "failed", "the stream's work failed"),
        ("unfit", "failed", "the stream's work failed"),
        ("public", "exit_1", "it broke"),
    ] {
        let id = host.open(json!(how));
        assert_eq!(
            host.next(&id, 0),
            json!({"items": [], "state": "failed", "error": {"code": code, "message": message}})
        );
    }
    let refused = host.call("open", json!({"parameters": "refuse"}));
    assert_eq!(refused, Err("no_file".into()));
}

#[test]
fn values() {
    let mut deep = json!(0);
    for _ in 0..60 {
        deep = json!([deep]); // as deep as an answer can carry
    }
    let kept = deep.clone();
    let mut host = Host::new(EventStreamOptions::default(), move |_| {
        let deep = deep.clone();
        Ok(move |stream: EventStream| {
            for bad in [json!([deep]), json!("x".repeat(1 << 20))] {
                assert_eq!(stream.write(bad), Err(StreamError::Invalid));
            }
            let not_json = HashMap::from([(vec![1], 1)]);
            assert_eq!(stream.write(not_json), Err(StreamError::Invalid));
            stream.write(json!({"text": "h\u{e9}llo", "f": 0.1 + 0.2}))?;
            stream.write(&deep)?;
            stream.write("x".repeat((1 << 20) - 2))?; // with its quotes, all a read may carry
            stream.write(())?;
            Ok(())
        })
    });
    let id = host.open(json!(null));
    host.working(0);
    let first = host.next(&id, 0);
    assert_eq!(first["items"][0]["value"]["text"], "h\u{e9}llo");
    assert_eq!(first["items"][1]["value"], kept);
    assert_eq!(first["items"].as_array().unwrap().len(), 2);
    assert_eq!(host.next(&id, 2)["items"].as_array().unwrap().len(), 1);
    assert_eq!(
        host.next(&id, 3),
        json!({"items": [{"seq": 4, "value": null}], "state": "done"})
    );
}

#[test]
fn a_connection_no_thread_reads_has_no_streams() {
    let open = |_| Ok(|_: EventStream| Ok(()));
    let mut host = Host::in_mode(EventStreamOptions::default(), Mode::Inline, open);
    let refused = host.call("open", json!({"parameters": null}));
    assert_eq!(refused, Err("unsupported".into()));
}

#[test]
fn a_host_that_leaves_ends_the_streams_with_the_guest() {
    let (dropped, ended) = mpsc::channel();
    let dropped = Mutex::new(dropped);
    let streams = EventStreams::new(EventStreamOptions::default(), move |_| {
        let dropped = lock(&dropped).clone();
        Ok(move |stream: EventStream| {
            let result = stream.input();
            dropped.send(result.unwrap_err()).unwrap();
            Ok(())
        })
    })
    .unwrap();
    let fields = Fields::of(json!({"parameters": null}), &["parameters"]).unwrap();
    streams.0.open(fields, "host".into(), None).unwrap();
    drop(streams);
    assert_eq!(ended.try_recv(), Ok(StreamError::Closed));
}

#[test]
fn bounds_out_of_range_are_refused() {
    for change in [
        (|o| o.capacity = 0) as fn(&mut EventStreamOptions),
        |o| o.capacity = 1025,
        |o| o.max_items = 0,
        |o| o.max_inputs = 0,
        |o| o.max_bytes = 100,
        |o| o.lifetime = "forever".into(),
    ] {
        let mut options = EventStreamOptions::default();
        change(&mut options);
        assert!(EventStreams::new(options, |_| Ok(|_: EventStream| Ok(()))).is_err());
    }
}
