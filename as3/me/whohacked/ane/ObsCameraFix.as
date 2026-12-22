package me.whohacked.ane
{
	import flash.external.ExtensionContext;
	
	
	// makes the OBS Virtual Camera send frames to AIR on Windows.
	// call install() once, before the first use of Camera.getCamera():
	// https://github.com/airsdk/Adobe-Runtime-Support/issues/2567
	public class ObsCameraFix
	{
		private static const EXTENSION_ID:String = "me.whohacked.ane.ObsCameraFix";
		
		private static var __context:ExtensionContext;
		
		
		// returns:
		// "installed"      the fix is active
		// "noCamera"       OBS, or its virtual camera, is not installed
		// "unknownCamera"  the OBS camera is not built the way this fix expects, nothing was changed
		// "protected"      Windows refused the change
		// "notSupported"   the extension could not be loaded (not Windows, or missing from the app)
		public static function install():String
		{
			try
			{
				if (!__context) __context = ExtensionContext.createExtensionContext(EXTENSION_ID, null);
				
				return __context ? String(__context.call("install")) : "notSupported";
			}
			catch (e:Error) {}
			
			return "notSupported";
		}
		
		
		// how often the camera format was changed, for testing
		public static function get changedFormats():int
		{
			return __context ? int(__context.call("changedFormats")) : 0;
		}
	}
}
