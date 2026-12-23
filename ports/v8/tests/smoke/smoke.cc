// The least of V8: start it, make an isolate, run a script.
#include <stdio.h>
#include <string.h>

#include <memory>

#include "libplatform/libplatform.h"
#include "v8.h"

static std::unique_ptr<v8::Platform> platform;

extern "C" int smoke_start(void) {
  // No background threads yet, and no code at run time.
  v8::V8::SetFlagsFromString("--jitless --single-threaded");
  platform = v8::platform::NewSingleThreadedDefaultPlatform();
  v8::V8::InitializePlatform(platform.get());
  return v8::V8::Initialize();
}

extern "C" long smoke_run(const char *source, char *out, long size) {
  v8::Isolate::CreateParams params;
  std::unique_ptr<v8::ArrayBuffer::Allocator> allocator(v8::ArrayBuffer::Allocator::NewDefaultAllocator());
  params.array_buffer_allocator = allocator.get();
  v8::Isolate *isolate = v8::Isolate::New(params);
  long n = -1;
  {
    v8::Isolate::Scope isolate_scope(isolate);
    v8::HandleScope handles(isolate);
    v8::Local<v8::Context> context = v8::Context::New(isolate);
    v8::Context::Scope context_scope(context);
    v8::TryCatch caught(isolate);
    v8::Local<v8::String> text;
    v8::Local<v8::Script> script;
    v8::Local<v8::Value> value;
    if (v8::String::NewFromUtf8(isolate, source).ToLocal(&text) && v8::Script::Compile(context, text).ToLocal(&script) &&
        script->Run(context).ToLocal(&value)) {
      v8::String::Utf8Value utf8(isolate, value);
      n = utf8.length();
      snprintf(out, size, "%s", *utf8);
    } else if (caught.HasCaught()) {
      v8::String::Utf8Value utf8(isolate, caught.Exception());
      snprintf(out, size, "%s", *utf8);
    }
  }
  isolate->Dispose();
  return n;
}
