"""Require an app-only, layout-aware installation for the recovery image."""

from idf_py_actions.errors import FatalError


def action_extensions(base_actions, project_path):
    def block_direct_flash(ctx, global_args, tasks):
        for task in tasks:
            if task.name in {"flash", "erase-flash"} or task.name.endswith("-flash"):
                raise FatalError("Build the recovery image here. Install it with a layout-aware procedure.")

    return {"version": "1", "global_action_callbacks": [block_direct_flash]}
