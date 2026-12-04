"""Route writes through the ETOS recovery firmware and layout installer."""

from idf_py_actions.errors import FatalError


def action_extensions(base_actions, project_path):
    def block_direct_flash(ctx, global_args, tasks):
        for task in tasks:
            if task.name == "flash" or (task.name.endswith("-flash") and task.name != "erase-flash"):
                raise FatalError("Use tools/flash-watch.sh for a slot-only update or erased-device provisioning.")

    return {"version": "1", "global_action_callbacks": [block_direct_flash]}
