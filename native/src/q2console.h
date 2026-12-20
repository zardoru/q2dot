#pragma once

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

namespace godot {

// The engine singleton. Autoloaded as "Console". Owns cmd/cvar/cbuf and drives
// the Quake-style frame: Cbuf_Execute -> server frame -> client frame.
class Q2Console : public Node {
    GDCLASS(Q2Console, Node)

public:
    static Q2Console *singleton;

    Q2Console();
    ~Q2Console();

    void _ready() override;
    void _physics_process(double delta) override;
    void _process(double delta) override;
    void _notification(int what);
    void _unhandled_input(const Ref<InputEvent> &event) override;

    void execute(const String &text);         // append to command buffer
    void execute_now(const String &text);     // run immediately
    PackedStringArray complete(const String &partial);
    String get_cvar(const String &name);
    void set_cvar(const String &name, const String &value);
    void set_view(Node3D *view);
    Node3D *get_view() const { return view; }
    void set_console_open(bool open);
    bool is_console_open() const { return console_open; }
    String drain_output();

    void print_text(const char *text);

protected:
    static void _bind_methods();

private:
    void init_engine();
    bool initialized = false;
    bool console_open = false;
    Node3D *view = nullptr;
    String pending_output;
};

}  // namespace godot
