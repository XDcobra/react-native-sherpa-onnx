/*
 * Core ML / Apple Neural Engine detection for getCoreMlSupport (AccelerationSupport).
 * Used only on iOS.
 */

import Foundation
import CoreML

@objc(SherpaOnnxCoreMLHelper)
public class SherpaOnnxCoreMLHelper: NSObject {

    /// True if the device has an Apple Neural Engine that third-party Core ML models can use.
    /// iOS 17+: Core ML's compute devices. Before iOS 17 the hardware model is the only signal:
    /// A12 and later (iPhone11,x+, iPad8,x+), the rule ONNX Runtime's CoreML EP uses as well.
    /// The simulator has no Neural Engine.
    @objc public static func hasAppleNeuralEngine() -> Bool {
        #if targetEnvironment(simulator)
        return false
        #else
        if #available(iOS 17.0, *) {
            for device in MLModel.availableComputeDevices {
                if case .neuralEngine(_) = device {
                    return true
                }
            }
            return false
        }
        return hasNeuralEngineByModel(machine: machineIdentifier())
        #endif
    }

    /// `uname().machine`, e.g. "iPhone11,8".
    static func machineIdentifier() -> String {
        var info = utsname()
        uname(&info)
        return withUnsafePointer(to: &info.machine) {
            $0.withMemoryRebound(to: CChar.self, capacity: MemoryLayout.size(ofValue: info.machine)) {
                String(cString: $0)
            }
        }
    }

    /// A12 or later: iPhone major >= 11, iPad major >= 8.
    @objc public static func hasNeuralEngineByModel(machine: String) -> Bool {
        func major(_ prefix: String) -> Int? {
            guard machine.hasPrefix(prefix) else { return nil }
            let rest = machine.dropFirst(prefix.count)
            return Int(rest.prefix { $0.isNumber })
        }
        if let m = major("iPhone") { return m >= 11 }
        if let m = major("iPad") { return m >= 8 }
        return false
    }
}
