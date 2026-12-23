// V8's shell, as src/d8/d8.h declares it.
namespace v8 {
class Shell {
 public:
  static int Main(int argc, char* argv[]);
};
}  // namespace v8

extern "C" int d8_main(int argc, char* argv[]) { return v8::Shell::Main(argc, argv); }
