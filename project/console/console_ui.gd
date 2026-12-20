extends CanvasLayer
## Drop-down console UI. The engine side (cmd/cvar/cbuf) lives in the
## Q2Console native singleton this node is a child of.

@onready var console: Node = get_parent()
@onready var panel: Panel = $Panel
@onready var log_label: RichTextLabel = $Panel/VBox/Log
@onready var input: LineEdit = $Panel/VBox/Input

var history: PackedStringArray = []
var history_pos := 0
const MAX_LINES := 2000

func _ready() -> void:
	panel.visible = false
	console.console_toggled.connect(_on_toggled)
	input.text_submitted.connect(_on_submit)
	input.gui_input.connect(_on_input_gui)

func _process(_delta: float) -> void:
	var out: String = console.drain_output()
	if out != "":
		log_label.add_text(out)
		if log_label.get_line_count() > MAX_LINES:
			var t := log_label.get_parsed_text()
			log_label.clear()
			log_label.add_text(t.substr(t.length() / 2))

func _on_toggled(open: bool) -> void:
	panel.visible = open
	if open:
		input.grab_focus()
		input.clear()
	else:
		input.release_focus()

func _on_submit(text: String) -> void:
	input.clear()
	log_label.add_text("]" + text + "\n")
	if text.strip_edges() == "":
		return
	history.append(text)
	history_pos = history.size()
	console.execute(text)

func _on_input_gui(ev: InputEvent) -> void:
	if ev is InputEventKey and ev.pressed:
		match ev.keycode:
			KEY_QUOTELEFT, KEY_ESCAPE:
				console.set_console_open(false)
				get_viewport().set_input_as_handled()
			KEY_UP:
				if history.size() > 0:
					history_pos = max(0, history_pos - 1)
					input.text = history[history_pos]
					input.caret_column = input.text.length()
				get_viewport().set_input_as_handled()
			KEY_DOWN:
				if history_pos < history.size() - 1:
					history_pos += 1
					input.text = history[history_pos]
				else:
					history_pos = history.size()
					input.text = ""
				input.caret_column = input.text.length()
				get_viewport().set_input_as_handled()
			KEY_TAB:
				_complete()
				get_viewport().set_input_as_handled()
			KEY_PAGEUP:
				log_label.get_v_scroll_bar().value -= log_label.size.y / 2
			KEY_PAGEDOWN:
				log_label.get_v_scroll_bar().value += log_label.size.y / 2

func _complete() -> void:
	var t := input.text.strip_edges(true, false)
	if t == "" or t.contains(" "):
		return
	var matches: PackedStringArray = console.complete(t)
	if matches.size() == 1:
		input.text = matches[0] + " "
	elif matches.size() > 1:
		log_label.add_text("]" + t + "\n")
		for m in matches:
			log_label.add_text("  " + m + "\n")
		var prefix := matches[0]
		for m in matches:
			while not m.to_lower().begins_with(prefix.to_lower()):
				prefix = prefix.substr(0, prefix.length() - 1)
		input.text = prefix
	input.caret_column = input.text.length()
