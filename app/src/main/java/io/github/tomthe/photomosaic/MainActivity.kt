package io.github.tomthe.photomosaic

import android.Manifest
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import io.github.tomthe.photomosaic.ui.CropScreen
import io.github.tomthe.photomosaic.ui.DrawScreen
import io.github.tomthe.photomosaic.ui.HomeScreen
import io.github.tomthe.photomosaic.ui.ResultScreen
import io.github.tomthe.photomosaic.ui.SetupScreen

class MainActivity : ComponentActivity() {
    private val vm: MainViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        setContent { AppTheme { AppContent(vm) } }
    }

    override fun onStart() {
        super.onStart()
        vm.refresh()
    }
}

@Composable
fun AppTheme(content: @Composable () -> Unit) {
    val dark = isSystemInDarkTheme()
    val context = LocalContext.current
    val colors = when {
        Build.VERSION.SDK_INT >= 31 -> if (dark) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
        dark -> darkColorScheme()
        else -> lightColorScheme()
    }
    MaterialTheme(colors, content = content)
}

@Composable
fun AppContent(vm: MainViewModel) {
    val permissions = rememberLauncherForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { vm.refresh() }
    val ask = {
        permissions.launch(
            if (Build.VERSION.SDK_INT >= 33) arrayOf(Library.permission, Manifest.permission.POST_NOTIFICATIONS)
            else arrayOf(Library.permission),
        )
    }
    val snackbar = remember { SnackbarHostState() }
    LaunchedEffect(vm.message) { vm.message?.let { snackbar.showSnackbar(it); vm.message = null } }
    BackHandler(vm.stack.size > 1) { vm.back() }
    Surface(Modifier.fillMaxSize()) {
        Box {
            when (val s = vm.screen) {
                Screen.Home -> HomeScreen(vm, ask)
                Screen.Crop -> CropScreen(vm)
                Screen.Draw -> DrawScreen(vm)
                Screen.Setup -> SetupScreen(vm)
                is Screen.Result -> ResultScreen(vm, s.id)
            }
            SnackbarHost(snackbar, Modifier.align(Alignment.BottomCenter).navigationBarsPadding())
        }
    }
}
