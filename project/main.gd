extends Node3D
## Master scene. Hands the view node to the Console singleton, which owns the
## Quake-style frame loop (cbuf -> server -> client -> refresh).

@export var startup_command := "map base1"

func _ready() -> void:
	Console.set_view($View)
	# command line "+map foo" etc. take precedence over the startup command
	var has_plus := false
	for a in OS.get_cmdline_user_args():
		if a.begins_with("+"):
			has_plus = true
	if not has_plus and startup_command != "":
		Console.execute(startup_command)
