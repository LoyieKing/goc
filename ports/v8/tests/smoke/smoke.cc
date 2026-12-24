// The least of V8: start it, make isolates, run scripts.
#include <stdio.h>

#include <memory>

#include "libplatform/libplatform.h"
#include "v8.h"

static std::unique_ptr<v8::Platform> platform;

extern "C" int smoke_start(const char *flags) {
  // The platform has no worker threads, so V8 must post nothing to them
  // (MemoryPool does, once an isolate has lived for some seconds).
  v8::V8::SetFlagsFromString("--single-threaded");
  v8::V8::SetFlagsFromString(flags);
  platform = v8::platform::NewSingleThreadedDefaultPlatform();
  v8::V8::InitializePlatform(platform.get());
  return v8::V8::Initialize();
}

// An isolate with one context. One goroutine at a time may use it.
struct Session {
  std::unique_ptr<v8::ArrayBuffer::Allocator> allocator{v8::ArrayBuffer::Allocator::NewDefaultAllocator()};
  v8::Isolate *isolate;
  v8::Global<v8::Context> context;
};

extern "C" Session *smoke_open() {
  Session *s = new Session;
  v8::Isolate::CreateParams params;
  params.array_buffer_allocator = s->allocator.get();
  s->isolate = v8::Isolate::New(params);
  v8::Isolate::Scope isolate_scope(s->isolate);
  v8::HandleScope handles(s->isolate);
  s->context.Reset(s->isolate, v8::Context::New(s->isolate));
  return s;
}

extern "C" void smoke_close(Session *s) {
  s->context.Reset();
  s->isolate->Dispose();
  delete s;
}

extern "C" void smoke_eval(Session *s, const char *source, char *out, long size) {
  v8::Isolate *isolate = s->isolate;
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handles(isolate);
  v8::Local<v8::Context> context = s->context.Get(isolate);
  v8::Context::Scope context_scope(context);
  v8::TryCatch caught(isolate);
  v8::Local<v8::String> text;
  v8::Local<v8::Script> script;
  v8::Local<v8::Value> value;
  if (v8::String::NewFromUtf8(isolate, source).ToLocal(&text) && v8::Script::Compile(context, text).ToLocal(&script) &&
      script->Run(context).ToLocal(&value)) {
    v8::String::Utf8Value utf8(isolate, value);
    snprintf(out, size, "%s", *utf8);
  } else if (caught.HasTerminated()) {
    snprintf(out, size, "terminated");
  } else {
    v8::String::Utf8Value utf8(isolate, caught.Exception());
    snprintf(out, size, "%s", *utf8);
  }
}

// From any goroutine.
extern "C" void smoke_terminate(Session *s) { s->isolate->TerminateExecution(); }
