# STM32-Based Embedded Web Server

## Overview

An embedded HTTP web server developed using STM32 and the W5500 Ethernet controller. The system provides a browser-based interface for network configuration and SD card management without requiring an external server.

The implementation uses SPI for Ethernet communication, SDIO with FatFs for SD card operations, and UART for debugging and hardware validation.



## System Architecture

```mermaid
flowchart LR
    A[Web Browser] <-->|HTTP / TCP-IP| B[W5500]
    B <-->|SPI| C[STM32]
    C <-->|SDIO / FatFs| D[SD Card]
    C -->|UART| E[Debug Terminal]
    D --- F[Network Configuration]
    D --- G[File Storage]
```

## 1. IP Configuration

The device supports automatic IP assignment through DHCP and user-defined static IP configuration through the web interface.

### Functionality

- Automatic IP assignment using DHCP.
- Configuration of static IP address, subnet mask, gateway and DNS.
- Validation of network parameters before saving.
- Persistent storage of network configuration in `CONFIG.TXT` on the SD card.
- Read-back verification of the saved configuration before rebooting.
- Automatic retrieval and application of saved settings after restart.
- Boot-counter-based DHCP recovery when the configured static IP becomes inaccessible.
- Factory-default IP fallback if DHCP assignment fails.

### 1.1 Network Initialization Flow

```mermaid
flowchart TD
    A[Power ON] --> B[Initialize STM32 Peripherals]
    B --> C[Mount SD Card]
    C --> D[Initialize W5500]
    D --> E{Valid Saved Configuration?}

    E -->|Yes| F{Recovery Required or DHCP Enabled?}
    E -->|No| H[Start DHCP]

    F -->|No| G[Apply Saved Static IP]
    F -->|Yes| H

    H --> I{DHCP Successful?}
    I -->|Yes| J[Apply Assigned IP]
    I -->|No| K[Apply Factory Default IP]

    G --> L[Start HTTP Server]
    J --> L
    K --> L

    L --> M[Access Web Interface]
```

### 1.2 DHCP Assignment and Recovery

When a valid static IP configuration is unavailable, the device attempts to obtain an IP address from the DHCP server.

A persistent boot counter is maintained on the SD card. If the device reaches five startup attempts without successful static-mode webpage delivery, DHCP recovery is activated.

This allows the user to regain access to the device when an incorrect static IP configuration has been saved.

**UART Output:**

```text
SD_ReadConfig: OK  IP=192.168.1.60  BOOT=5  REC=1

Trying DHCP...

DHCP SUCCESS!
DHCP loop exited
Final DHCP IP = 192.168.1.42
Network Configured
IP: 192.168.1.42
GW: 192.168.1.1
LINK ON
Active subnet: 255.255.255.0
HTTP server starting on port 80
HTML size = 82832
HTML sent = 82832
```

**Web interface accessed using the DHCP-assigned IP:**

![DHCP Assigned IP](STM32-W5500-SD_Embedded_webserver/Dashboard.png)

### 1.3 Static IP Configuration

The user can configure the IP address, subnet mask, gateway and DNS server directly through the device configuration page.

![Network Configuration](STM32-W5500-SD_Embedded_webserver/Network-configuration.png)

### Static IP Configuration Flow

```mermaid
flowchart TD
    A[Enter Network Parameters] --> B[Save and Reboot]
    B --> C[Send HTTP Request to STM32]
    C --> D{Validate Network Parameters}

    D -->|Invalid| E[Return Error]
    D -->|Valid| F[Write Configuration to SD Card]

    F --> G[Read Back Saved Configuration]
    G --> H{Verification Successful?}

    H -->|No| E
    H -->|Yes| I[Send Success Response]
    I --> J[Reboot STM32]
    J --> K[Read CONFIG.TXT]
    K --> L[Apply New Static IP to W5500]
    L --> M[Start HTTP Server]
    M --> N[Access Webpage Using New IP]
```

The configuration is stored on the SD card, allowing the device to retain its network settings after a power cycle.

**UART Output - Configuration Save and Verification:**

```text
SAVE REQUEST RECEIVED
sscanf returned = 16

SD_WriteConfig: OK  IP=192.168.1.50  BOOT=0
SD_ReadConfig: OK  IP=192.168.1.50  BOOT=0  REC=0
SD config verified: 192.168.1.50
```

**UART Output - Configuration Retrieval After Reboot:**

```text
UART3 Working

SD_ReadConfig: OK  IP=192.168.1.50  BOOT=0  REC=0
```

**Result:** The device can be accessed using the newly configured static IP address `192.168.1.50` after rebooting.

---

## 2. SD Card Management

The SD card is interfaced with the STM32 using SDIO in 1-bit mode and the FatFs filesystem.

It is used for persistent network configuration storage and general-purpose file management through the embedded web interface.

### Functionality

- SD card initialization and FAT32 filesystem mounting.
- Display of total, used and available storage capacity.
- 64-bit storage capacity calculations.
- Browsing of root directories and subdirectories.
- Uploading files from the computer to the SD card.
- Support for multiple file formats, including JSON, CSV and TXT.
- Preservation of original filenames.
- Viewing text-based file contents through the browser.
- Downloading and deleting files.
- Chunk-based file transfers to reduce STM32 RAM usage.
- Temporary-file-based replacement of existing uploaded files.

### 2.1 SD Card Initialization

```mermaid
flowchart TD
    A[Initialize SDIO] --> B[Initialize SD Card]
    B --> C[Link FatFs Driver]
    C --> D{Mount Filesystem}

    D -->|Failed| E[Report Mount Error]
    D -->|Successful| F[Check UPLOADS Directory]

    F --> G[Read Network Configuration]
    G --> H[Enable SD Card HTTP Operations]
    H --> I[Access SD Card Manager]
```

**UART Output:**

```text
UART3 Working
FatFs LinkDriver result = 0, SDPath = 0:/
Starting SD init... attempt 1
HAL_SD_Init = 0, error = 0x00000000
SD 1-bit configuration = 0
SD ready: blocks=31116288, block size=512

Mount Result = 0
SD CARD MOUNT SUCCESS
```

### 2.2 Storage Capacity Monitoring

The firmware retrieves the filesystem information using the FatFs `f_getfree()` function.

Storage capacity is calculated using 64-bit arithmetic to support SD cards with capacities greater than 4 GB.

```text
Cluster Size = Sectors per Cluster x Sector Size

Total Capacity = Total Clusters x Cluster Size

Free Capacity = Free Clusters x Cluster Size

Used Capacity = Total Capacity - Free Capacity
```

The calculated values are returned to the browser as a JSON response through the `/sdinfo` HTTP endpoint.

**Observed Storage Information:**

| Parameter | Observed Value |
|-----------|----------------|
| Total Capacity | 14.83 GiB |
| Used Capacity | 1.94 MiB |
| Free Capacity | Approximately 14.83 GiB |
| Storage Utilization | 0.01276% |

![SD Card Storage](STM32-W5500-SD_Embedded_webserver/SD card Info.png)

### 2.3 File Upload

Files can be selected from the computer and uploaded directly to the SD card through the web interface.

The uploaded files are stored inside the `UPLOADS` directory with their original filenames.

![File Selection](STM32-W5500-SD_Embedded_webserver/File selection.png)

### File Upload Implementation Flow

```mermaid
flowchart TD
    A[Select File from Computer] --> B[Send HTTP POST Request]
    B --> C[STM32 Receives Request via W5500]
    C --> D[Validate Filename and File Size]
    D --> E{Sufficient SD Card Space?}

    E -->|No| F[Return Error]
    E -->|Yes| G[Create Temporary File]

    G --> H[Receive File Data in Chunks]
    H --> I[Write Data Using FatFs]
    I --> J{Complete File Received?}

    J -->|No| H
    J -->|Yes| K[Verify Written Byte Count]
    K --> L[Close and Rename Temporary File]
    L --> M[Store File in UPLOADS Directory]
    M --> N[Return Upload Success]
    N --> O[Refresh File Manager]
```

**UART Output:**

```text
Upload complete: 11506 bytes in 737 ms
```

**Upload Result:**

- File: `live-data (1).json`
- File size: 11,506 bytes
- Upload duration: 737 ms
- Destination: `/UPLOADS/live-data (1).json`

![Successful File Upload](STM32-W5500-SD_Embedded_webserver/File Upload Success.png)

### 2.4 Directory Browsing and File Management

The file manager allows the user to browse the complete SD card filesystem, including the root directory and subdirectories.

The firmware uses FatFs directory operations to retrieve filenames, file sizes and directory information.

The following operations are available:

| Operation | Description |
|-----------|-------------|
| Open | Navigate into a directory |
| Parent Folder | Return to the previous directory |
| View | Display text-based file contents |
| Download | Transfer a file to the computer |
| Delete | Remove a selected file |
| Refresh | Retrieve the updated directory contents |

Network configuration files are protected against deletion through the file manager.

### 2.5 File Viewing and Downloading

Files are read from the SD card and transmitted to the browser in smaller chunks instead of loading the entire file into STM32 RAM.

This enables the device to transfer files larger than its available RAM.

### File Transfer Implementation Flow

```mermaid
flowchart TD
    A[Select View or Download] --> B[Send HTTP GET Request]
    B --> C[Validate Requested File Path]
    C --> D[Open File Using FatFs]
    D --> E[Read File Size]
    E --> F[Send HTTP Response Header]
    F --> G[Read File Chunk from SD Card]
    G --> H[Transmit Chunk Through W5500]
    H --> I{End of File?}

    I -->|No| G
    I -->|Yes| J[Close File]
    J --> K[Complete Browser Transfer]
```

**UART Output - Text File Transfer:**

```text
File sent: 64/64 bytes, read result=0
```

**UART Output - Large JSON File Transfer:**

```text
File sent: 1150143/1150143 bytes, read result=0
```

The system successfully transmitted a JSON file of approximately 1.10 MiB from the SD card to the browser.

![Large JSON File Viewing](STM32-W5500-SD_Embedded_webserver/SD File view.png)
---

## 3. HTTP Endpoints

| Method | Endpoint | Function |
|--------|----------|----------|
| GET | `/` | Serve embedded webpage |
| GET | `/saveip` | Save network configuration |
| GET | `/sdinfo` | Retrieve SD card storage information |
| GET | `/ls` | List root directory contents |
| GET | `/ls?name=folder` | List subdirectory contents |
| POST | `/upload?name=filename` | Upload a file |
| GET | `/file?name=filename` | View file contents |
| GET | `/file?name=filename&dl=1` | Download a file |
| GET | `/delfile?name=filename` | Delete a file |

## 4. Hardware Validation Results

| Functionality | Result |
|---------------|--------|
| W5500 Ethernet Communication | Successful |
| DHCP IP Assignment | Successful |
| Static IP Configuration | Successful |
| Configuration Persistence After Reboot | Successful |
| DHCP Recovery | Successful |
| SD Card Initialization and Mounting | Successful |
| Storage Capacity Monitoring | Successful |
| Root and Subdirectory Browsing | Successful |
| JSON, CSV and TXT File Management | Successful |
| File Upload | Successful |
| Large File Transfer (1.10 MiB) | Successful |

## 5. Hardware and Software

- STM32F4 Microcontroller
- W5500 Ethernet Controller
- SPI Communication
- SDIO (1-bit mode)
- FatFs / FAT32
- UART Debugging
- STM32CubeIDE
- Embedded C
- HTML, CSS and JavaScript

## Note

The web interface is intended for development and testing on a trusted local network. HTTP communication is unencrypted, and the demonstration login does not provide server-side authentication.
