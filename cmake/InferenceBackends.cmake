# Vulkan is the supported accelerator. CPU remains required for host operations
# and for tensors that cannot be offloaded. Keep other backends disabled on all
# platforms, including macOS where upstream otherwise enables Metal by default.
set(GGML_VULKAN ON CACHE BOOL "Build the Vulkan inference backend")
set(GGML_CPU ON CACHE BOOL "Build CPU support for host operations and fallback" FORCE)

foreach(backend HIP CUDA METAL MUSA SYCL OPENCL WEBGPU RPC ZDNN VIRTGPU VIRTGPU_BACKEND OPENVINO HEXAGON ZENDNN ACCELERATE BLAS BACKEND_DL)
    if(GGML_${backend})
        message(FATAL_ERROR "GGML_${backend} is unsupported by Octopus; Vulkan is the only accelerator. Use a fresh build directory when migrating backends.")
    endif()
    set(GGML_${backend} OFF CACHE BOOL "Unsupported Octopus backend" FORCE)
endforeach()

# Upstream translates these legacy flags after loading our cache defaults.
# Reject them before they can re-enable an unsupported accelerator.
foreach(backend CUDA METAL RPC SYCL CUBLAS)
    if(LLAMA_${backend})
        message(FATAL_ERROR "LLAMA_${backend} is unsupported by Octopus; Vulkan is the only accelerator.")
    endif()
endforeach()
