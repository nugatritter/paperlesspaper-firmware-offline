import os
from pathlib import Path
Import("env")

profile_variables = ("PANEL_TRUST_CONFIG", "PANEL_EMERGENCY_CONFIG", "PANEL_FIXED_IMAGE_CONFIG")
project_dir = Path(env.subst("$PROJECT_DIR"))
file_profiles = {}

def apply_env_vars():
    try:
        if not (project_dir / ".env").is_file():
            print("Warning: .env file not found.")
            return

        with (project_dir / ".env").open(encoding="utf-8-sig") as f:
            for line in f:
                if line.strip() and not line.startswith("#"):
                    parts = line.strip().split("=", 1)
                    if len(parts) == 2:
                        key = parts[0].strip()
                        value = parts[1].strip()
                        # 1. REMOVE OUTER QUOTES 
                        if (value.startswith('"') and value.endswith('"')) or \
                           (value.startswith("'") and value.endswith("'")):
                            value = value[1:-1]
                        if key in profile_variables:
                            file_profiles[key] = value
                            continue
                        # 2. ESCAPE NEWLINES (Vital for the Cert)
                        value = value.replace(r"\n", r"\\n")
                        # 3. ESCAPE INTERNAL QUOTES
                        value = value.replace(r'"', r'\"')

                        env.Append(CPPDEFINES=[
                            (key, f'\\"{value}\\"')
                        ])

    except Exception as e:
        print(f"Error processing .env: {e}")

apply_env_vars()
if env.subst("$PIOENV").endswith("-managed"):
    for name in profile_variables:
        value = os.environ.get(name, file_profiles.get(name, ""))
        if not value:
            if name == "PANEL_TRUST_CONFIG":
                raise ValueError(f"Set {name} in the environment or {project_dir / '.env'} to the public management trust header")
            continue
        header = (project_dir / Path(value).expanduser()).resolve()
        if not header.is_file():
            raise ValueError(f"{name} does not point to a header file: {header}")
        env.Append(CPPDEFINES=[(name, env.StringifyMacro(header.as_posix()))])
