# Repository instructions

Read the repository-root `AGENTS.md` before working on a task. It is the single source of project working rules. Load its task-relevant context and workflows on demand. If file access is unavailable, state that limitation.

The ai-lab template lives in the `vendor/ai-lab` git submodule. Run its checks against this repository with `python3 vendor/ai-lab/scripts/check.py --root .`; do not run the template's initialization scripts here. `vendor/ai-lab/skills/ai-lab-adapt/SKILL.md` describes how to re-adopt or upgrade the template rules.

Do not assume listed URLs have been read. Do not automatically build, fetch external repositories, or install dependencies on workspace open.
