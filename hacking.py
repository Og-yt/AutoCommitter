import sys
import time
import subprocess
import os
import shutil
import tempfile
import locale

from Scripts.extract_build_errors import extract_error_sections

# import ...

# --- 設定 ---
# 監視対象の拡張子
WATCH_EXTENSIONS = ("Makefile", ".c", ".h", ".cpp", ".hpp")
# 実行ファイル名
EXECUTABLE = "AutoCommitter.exe"
# ビルドコマンド
BUILD_CMD = [r"C:\msys64\mingw64\bin\mingw32-make.exe"]
RUNTIME_DLLS = (
    "libgcc_s_seh-1.dll",
    "libstdc++-6.dll",
    "libwinpthread-1.dll",
)
ERROR_TMP = "build-errors.tmp"


def run_build():
    """Run the build, preserve its output, and isolate compiler errors."""
    error_tmp = os.path.abspath(ERROR_TMP)
    try:
        os.remove(error_tmp)
    except FileNotFoundError:
        pass

    encoding = locale.getpreferredencoding(False)
    process = subprocess.Popen(
        BUILD_CMD,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding=encoding,
        errors="replace",
        bufsize=1,
    )
    output = []
    assert process.stdout is not None
    for line in process.stdout:
        print(line, end="", flush=True)
        output.append(line)

    return_code = process.wait()
    if return_code != 0:
        extracted = extract_error_sections("".join(output))
        if extracted:
            with open(error_tmp, "w", encoding="utf-8", newline="\n") as tmp_file:
                tmp_file.write(extracted + "\n")
            print(f"Compiler error extracted to: {error_tmp}")
    return return_code


def launch_application(runtime_dir):
    """MinGW runtime DLLs beside the executable take precedence over System32."""
    executable = os.path.abspath(EXECUTABLE)
    staged_executable = os.path.join(runtime_dir, EXECUTABLE)
    mingw_bin = os.path.dirname(BUILD_CMD[0])

    shutil.copy2(executable, staged_executable)
    for dll in RUNTIME_DLLS:
        shutil.copy2(os.path.join(mingw_bin, dll), runtime_dir)

    return subprocess.Popen(
        [staged_executable],
        cwd=os.path.dirname(executable),
    )


def get_file_mtime(filepath):
    """ファイルの最終更新時刻を取得する"""
    try:
        return os.stat(filepath).st_mtime
    except OSError:
        return 0
    except Exception as e:
        print(f"get_file_mtime EXCEPTION: {str(e)}")


def get_watch_files():
    """カレントディレクトリ内のソースファイルをリストアップする"""
    try:
        return [f for f in os.listdir(".") if f.endswith(WATCH_EXTENSIONS)]
    except Exception as e:
        print(f"List UP Error -> " + str(e))


def main():
    # スクリプトのあるディレクトリに作業ディレクトリを変更
    # これにより、どこから実行してもファイルパスやMakefileが正しく認識されます
    os.chdir(os.path.dirname(os.path.abspath(__file__)))

    # PATH環境変数にMinGWのbinフォルダを追加 (cc1エラーやpkg-config対策)
    mingw_bin = os.path.dirname(BUILD_CMD[0])
    if mingw_bin and os.path.exists(mingw_bin):
        os.environ["PATH"] = mingw_bin + os.pathsep + os.environ["PATH"]

        # PKG_CONFIG_PATHを設定 (GTK+の.pcファイルが見つからないエラー対策)
        mingw_root = os.path.dirname(mingw_bin)
        pkg_config_dirs = [
            os.path.join(mingw_root, "lib", "pkgconfig"),
            os.path.join(mingw_root, "share", "pkgconfig"),
        ]

        current_pkg_path = os.environ.get("PKG_CONFIG_PATH", "")
        valid_paths = [p for p in pkg_config_dirs if os.path.exists(p)]
        if valid_paths:
            os.environ["PKG_CONFIG_PATH"] = (
                os.pathsep.join(valid_paths) + os.pathsep + current_pkg_path
            )

    # --- デバッグ: GTK+環境の確認 ---
    print("\n[Debug] Checking GTK+ environment...")
    try:
        # pkg-config が GTK+ の情報を返せるか確認
        cflags = (
            subprocess.check_output(
                ["pkg-config", "--cflags", "gtk4"], stderr=subprocess.STDOUT
            )
            .decode()
            .strip()
        )
        print(f"pkg-config cflags: {cflags}")

        # GtkSourceViewを使用している場合はこちらも確認
        try:
            subprocess.check_output(["pkg-config", "--exists", "gtksourceview-5"])
            print("GtkSourceView-5: Found")
        except:
            print("GtkSourceView-5: Not Found")
    except subprocess.CalledProcessError as e:
        print(f"[Warning] pkg-config failed: {e.output.decode().strip()}")
    except Exception as e:
        print(f"[Error] Check failed: {e}")
    print("--------------------------------\n")

    # ビルドコマンドの存在確認
    if shutil.which(BUILD_CMD[0]) is None:
        print(f"\n[Error] コマンド '{BUILD_CMD[0]}' が見つかりません。")
        print("対処法: MinGWのbinフォルダを環境変数Pathに追加するか、")
        print(
            "        スクリプト内の BUILD_CMD を絶対パス(例: r'C:\\msys64\\ucrt64\\bin\\mingw32-make.exe')に変更してください。"
        )
        return

    print("--- Task Manager Build Watcher Started ---")
    watch_files = get_watch_files()
    print(f"Watching: {', '.join(watch_files)}")
    print("Press Ctrl+C to stop.")

    # 初回のタイムスタンプ取得
    last_mtimes = {f: get_file_mtime(f) for f in watch_files}

    process = None
    runtime_dir = tempfile.mkdtemp(prefix="MyLang-runtime-")

    try:
        # 初回ビルドと起動
        print("\n[Initial Build]")
        if run_build() == 0:
            print(f"Starting {EXECUTABLE}...")
            if os.path.exists(EXECUTABLE):
                process = launch_application(runtime_dir)
            else:
                print(f"[Error] {EXECUTABLE} が見つかりません。")
        else:
            print("Build failed.")

        while True:
            time.sleep(1)  # 1秒間隔でポーリング

            if process is not None:
                exit_code = process.poll()
                if exit_code is not None:
                    print(
                        f"{EXECUTABLE} exited with code {exit_code} "
                        f"(0x{exit_code & 0xFFFFFFFF:08X}).",
                        flush=True,
                    )
                    process = None

            current_files = get_watch_files()
            changed_file = None
            for f in current_files:
                mtime = get_file_mtime(f)
                if mtime != last_mtimes.get(f, 0):
                    changed_file = f
                    last_mtimes[f] = mtime
                    break  # 一つでも変更があればリロードプロセスへ

            if changed_file:
                try:
                    print(f"\nChange detected in: {changed_file}")

                    # 1. 起動中のプロセスがあれば終了させる (Windowsでは必須)
                    if process and process.poll() is None:
                        print("Stopping current process...")
                        process.terminate()
                        try:
                            process.wait(timeout=2)
                        except subprocess.TimeoutExpired:
                            process.kill()

                    # 2. 再ビルド
                    print("Rebuilding...")
                    if run_build() == 0:
                        # 3. 再起動
                        print("Restarting application...")
                        process = launch_application(runtime_dir)
                    else:
                        print("Build failed. Waiting for fix...")
                except Exception as e:
                    print("EXCEPTION: " + str(e))

    except KeyboardInterrupt:
        print("\nExiting watcher...")
    except Exception as e:
        print(f"EXCEPTION: {str(e)}")
    finally:
        if process and process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        try:
            shutil.rmtree(runtime_dir)
        except OSError as e:
            print(f"Runtime cleanup failed: {e}")


if __name__ == "__main__":
    main()
