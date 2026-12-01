# 🛠️ ST6 Trainer - Build & Environment Setup Guide

This document outlines the complete environment setup and build procedures for the **ST6 Trainer Tauri Application**, specifically covering the C++ scanner DLL (`st6_scanner`) with statically linked OpenCV and the overall Tauri project structure.

---

## 📋 Project Architecture Overview

```text
st6-trainer/
├── src/                      # Tauri Frontend (TypeScript)
├── src-tauri/                # Tauri backend (Rust)
│   ├── src/                  # Rust source code (loads st6_scanner.dll via FFI)
│   ├── tauri.conf.json       # configures app settings and window properties.
│   └── Cargo.toml            # manages Rust dependencies and package metadata.
├── scanner-cpp/              # C++ Scanner DLL Project
│   ├── opencv-4.12.0/        # OpenCV Source Code
│   ├── opencv-build/         # OpenCV Static Build Output (generated)
│   ├── build/                # st6_scanner Build Output (generated)
│   ├── CMakeLists.txt        # C++ build configuration
│   ├── scanner.cpp           # Scanner implementation
│   └── scanner_api.h         # FFI Header file
└── package.json              # Frontend & Tauri scripts
```

---

## 💻 Prerequisites

Ensure your development environment meets the following requirements:
* **OS**: Windows 10 / 11 (x64)
* **Compiler**: Visual Studio 2022 (MSVC) with C++ Desktop Development workload
* **Build Tools**: CMake (v3.16 or higher)
* **Node.js & npm**: For the Tauri frontend
* **Rust Toolchain**: Stable MSVC toolchain (`rustup default stable-msvc`)

---

## ⚙️ Step 1: Build OpenCV & C++ Scanner DLL

See the dedicated **[scanner-cpp/README.md](scanner-cpp/README.md)** for complete build instructions including:
- Downloading and building OpenCV 4.12.0 statically (`/MT`)
- Building the `st6_scanner.dll`
- Template pack setup
- API documentation and usage examples

---

## 🦀 Step 2: Build & Run the Tauri Application

Once the C++ scanner DLL is successfully compiled, you can proceed with the standard Tauri workflow.

1. Navigate to the project root:
   ```powershell
   cd ../..
   ```

2. Install frontend dependencies (if not already done):
   ```powershell
   npm install
   ```

3. Run Tauri in development mode:
   ```powershell
   npm run tauri dev
   ```
   or

   ```powershell
   cargo tauri dev
   ```

4. Build the Tauri production application:
   ```powershell
   npm run tauri build
   ```
   *Note: Ensure `st6_scanner.dll` is bundled correctly by Tauri's external binaries configuration (`tauri.conf.json`) if required for production deployment.*

---

## 🔍 Troubleshooting

* **`LNK2038: mismatch detected for 'RuntimeLibrary'`**:
  Ensure both OpenCV and `scanner-cpp` are configured with `-DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded"` (`/MT`).
* **Unresolved External Symbols in IPP**:
  Verify `-DWITH_IPP=OFF` was passed during the OpenCV CMake configuration.