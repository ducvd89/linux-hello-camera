# Detection (YOLOv8n-face), recognition (EdgeFace), optional AI anti-spoofing (MiniFAS /
# MobileNetV3), all on ONNX Runtime, plus the stb image code they share.
add_library(lhc_face STATIC
    common/onnx_session.cc
    detection/face_detection.cc
    detection/utils.cc
    recognition/face_recognition.cc
    antispoofing/face_as.cc
    enrolled_faces.cc
    stb_impl.cc
)
target_include_directories(lhc_face PUBLIC
    ${CMAKE_SOURCE_DIR}
    ${STB_INCLUDE_DIRS}
)
target_include_directories(lhc_face SYSTEM PUBLIC ${ONNXRUNTIME_INCLUDE_DIRS})
# The ONNX Runtime API is looked up when the first model loads (common/onnx_session.cc), not
# linked to by version: a binary built against one ONNX Runtime keeps working after the
# distribution updates it. Every file that includes the API header must see this.
target_compile_definitions(lhc_face PUBLIC ORT_API_MANUAL_INIT)
target_link_libraries(lhc_face PUBLIC
    lhc_core
    ${ONNXRUNTIME_LIB}
    ${CMAKE_DL_LIBS}
)
