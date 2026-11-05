import Foundation

func emit(_ object: [String: Any]) {
    if let data = try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys]),
       let text = String(data: data, encoding: .utf8) { print(text); fflush(stdout) }
}
do {
    if CommandLine.arguments.count == 2 && CommandLine.arguments[1] == "--self-check" {
        let result = try SCNetDSP().selfCheck()
        let object = try JSONSerialization.jsonObject(with: JSONEncoder().encode(result))
        emit(["event": "complete", "dsp_self_check": object])
    } else {
        guard CommandLine.arguments.count == 4 else {
            throw StemLabError.message("Usage: stemlab MODEL.mlmodelc INPUT_AUDIO NEW_OUTPUT_DIRECTORY | --self-check")
        }
        emit(["event": "start", "mode": "native file-to-four-stem", "compute": "cpuAndGPU"])
        let separator = try SCNetSeparator(modelURL: URL(fileURLWithPath: CommandLine.arguments[1]))
        let result = try separator.separate(inputURL: URL(fileURLWithPath: CommandLine.arguments[2]),
            outputDirectory: URL(fileURLWithPath: CommandLine.arguments[3]), progress: { p in
                emit(["event": "progress", "fraction": p.fraction, "completed_windows": p.completedWindows,
                      "total_windows": p.totalWindows, "first_processed_region_seconds": p.firstRegionSeconds as Any? ?? NSNull()])
            })
        emit(["event": "complete", "report": result.reportURL.path, "processing_seconds": result.processingSeconds,
              "duration_seconds": result.durationSeconds, "output_directory": result.directory.path])
    }
} catch {
    emit(["event": "error", "message": error.localizedDescription])
    exit(1)
}
