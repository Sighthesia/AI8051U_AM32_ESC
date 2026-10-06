#!/usr/bin/env python3
"""Host-side failure-injection tests for build-profile.sh transaction cleanup."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SELECTOR = "#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION"


def run_case(failure, profile="service"):
    with tempfile.TemporaryDirectory(prefix="am32-profile-test-") as tmp:
        repo = Path(tmp) / "repo"
        shutil.copytree(ROOT / "app" / "Inc", repo / "app/Inc")
        (repo / "app/Objects").mkdir(parents=True)
        (repo / "tools").mkdir()
        shutil.copy(ROOT / "tools/build-profile.sh", repo / "tools/build-profile.sh")
        shutil.copy(ROOT / "tools/verify-image-profile.py", repo / "tools/verify-image-profile.py")
        shutil.copy(ROOT / "tools/flash-app.sh", repo / "tools/flash-app.sh")
        fakebin = Path(tmp) / "bin"
        fakebin.mkdir()
        verifier = fakebin / "python3"
        verifier.write_text(
            "#!/bin/sh\n"
            "case \"$*\" in *verify-image-profile.py*) exit 0;; esac\n"
            "exec \"%s\" \"$@\"\n" % os.sys.executable,
            encoding="utf-8")
        verifier.chmod(0o755)
        cp = fakebin / "cp"
        cp.write_text(
            "#!/bin/sh\n"
            "if [ \"${AM32_PROFILE_TEST_FAIL:-}\" = archive-copy ] && "
            "[ \"$#\" -eq 2 ] && [ \"$(basename \"$1\")\" = AM32_AI8051U_b.hex ] && "
            "[ \"$(basename \"$2\")\" = AM32_AI8051U_b_service.hex ]; then exit 1; fi\n"
            "exec /usr/bin/cp \"$@\"\n", encoding="utf-8")
        cp.chmod(0o755)
        sed = fakebin / "sed"
        sed.write_text(
            "#!/usr/bin/env bash\n"
            "if [[ \"${AM32_PROFILE_TEST_FAIL:-}\" == selector-restore && \"$1\" == -i && \"$3\" == */app/Inc/esc_image_profile.h && \"$2\" == *ESC_IMAGE_PROFILE_PRODUCTION* ]]; then exit 1; fi\n"
            "exec /usr/bin/sed \"$@\"\n", encoding="utf-8")
        sed.chmod(0o755)
        build = repo / "tools/build-app.sh"
        build.write_text(
            "#!/usr/bin/env bash\nset -e\n"
            "if [ \"${AM32_PROFILE_TEST_FAIL:-}\" = profile-build ] && [ \"${AM32_PROFILE_BUILD:-0}\" = 1 ] && grep -q '^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_SERVICE$' app/Inc/esc_image_profile.h; then exit 91; fi\n"
            "if [ \"${AM32_PROFILE_TEST_FAIL:-}\" = production-build ] && [ \"${AM32_PROFILE_BUILD:-0}\" = 1 ] && grep -q '^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION$' app/Inc/esc_image_profile.h; then exit 93; fi\n"
            "mkdir -p app/Objects\n"
            "printf 'profile:%s' \"$(sed -n 's/^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_//p' app/Inc/esc_image_profile.h)\" > app/Objects/AM32_AI8051U.hex\n"
            "cp app/Objects/AM32_AI8051U.hex app/Objects/AM32_AI8051U_b.hex\n",
            encoding="utf-8")
        build.chmod(0o755)
        env = os.environ.copy()
        env["PATH"] = str(fakebin) + os.pathsep + env["PATH"]
        env["AM32_PROFILE_TEST_BUILD_APP"] = str(build)
        env["BUILD_TARGETS"] = "all"
        env.pop("AM32_PROFILE_TEST_FAIL", None)
        if failure:
            env["AM32_PROFILE_TEST_FAIL"] = failure
        if failure == "selector-restore":
            helper = repo / "tools/build-profile.sh"
            source = helper.read_text(encoding="utf-8")
            restore = "set_selector '#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION'"
            assert source.count(restore) == 1
            source = source.replace(restore, "false # injected selector restore failure", 1)
            helper.write_text(source, encoding="utf-8")
        proc = subprocess.run([str(repo / "tools/build-profile.sh"), profile],
                              cwd=repo, env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True)
        selector = (repo / "app/Inc/esc_image_profile.h").read_text(encoding="utf-8")
        defaults = (repo / "app/Objects/AM32_AI8051U.hex",
                    repo / "app/Objects/AM32_AI8051U_b.hex")
        if failure:
            assert proc.returncode != 0, proc.stdout
            assert SELECTOR in selector, "selector was not restored after failure"
            assert not any(path.exists() for path in defaults), "unknown default HEX survived failure"
        else:
            assert proc.returncode == 0, proc.stdout
            assert SELECTOR in selector, "successful build did not restore production selector"
            assert all(path.is_file() for path in defaults), "production defaults missing"
            if profile == "production":
                assert (repo / "app/Objects/production/AM32_AI8051U.hex").is_file()
                assert (repo / "app/Objects/production/AM32_AI8051U_b.hex").is_file()
            else:
                assert (repo / "app/Objects/service/AM32_AI8051U_service.hex").is_file()
                assert (repo / "app/Objects/service/AM32_AI8051U_b_service.hex").is_file()


def main():
    for failure in ("profile-build", "archive-copy", "selector-restore",
                    "production-build"):
        run_case(failure)
        print("rejected and cleaned: %s" % failure)
    run_case(None)
    run_case(None, "production")
    print("success restored selector, archived A/B, and retained production defaults")


if __name__ == "__main__":
    main()
