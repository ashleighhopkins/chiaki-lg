import CoreImage
import Foundation
let file = URL(fileURLWithPath: "build-webos/screens/qr.png")
let image = CIImage(contentsOf: file)!
let detector = CIDetector(ofType: CIDetectorTypeQRCode, context: nil, options:[CIDetectorAccuracy: CIDetectorAccuracyHigh])!
let matches = detector.features(in: image).compactMap { ($0 as? CIQRCodeFeature)?.messageString }
guard matches == ["OFFLINE PREVIEW ONLY - NO ACCOUNT - NO SIGN IN " + String(repeating: "0", count: 128)] else {exit(1)}
print("Offline QR decoded")
