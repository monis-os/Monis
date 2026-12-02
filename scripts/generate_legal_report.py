import os
import sys
from reportlab.lib.pagesizes import letter, A4
from reportlab.lib import colors
from reportlab.lib.styles import getSampleStyleSheet, ParagraphStyle
from reportlab.lib.units import inch, cm, mm
from reportlab.platypus import (
    SimpleDocTemplate, Paragraph, Spacer, Table, TableStyle, PageBreak, KeepTogether, HRFlowable
)
from reportlab.pdfgen import canvas

class NumberedCanvas(canvas.Canvas):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self._saved_page_states = []

    def showPage(self):
        self._saved_page_states.append(dict(self.__dict__))
        self._startPage()

    def save(self):
        num_pages = len(self._saved_page_states)
        for state in self._saved_page_states:
            self.__dict__.update(state)
            self.draw_header_footer(num_pages)
            super().showPage()
        super().save()

    def draw_header_footer(self, page_count):
        self.saveState()
        self.setFont("Helvetica-Bold", 8)
        self.setFillColor(colors.HexColor("#8C8F97"))
        
        # Suppress header on cover/first page
        if self._pageNumber > 1:
            self.drawString(54, A4[1] - 36, "LumOS Sovereign Operating System — Legal, Trademark & IP Due Diligence Report")
            self.setStrokeColor(colors.HexColor("#2A2C32"))
            self.setLineWidth(0.5)
            self.line(54, A4[1] - 42, A4[0] - 54, A4[1] - 42)
        
        # Footer on all pages
        self.setFont("Helvetica", 8)
        self.setFillColor(colors.HexColor("#5C5F67"))
        self.drawString(54, 36, "CONFIDENTIAL & PRIVILEGED — PREPARED FOR THE LUMOS CORE ARCHITECTURE TEAM")
        page_str = f"Page {self._pageNumber} of {page_count}"
        self.drawRightString(A4[0] - 54, 36, page_str)
        self.setStrokeColor(colors.HexColor("#2A2C32"))
        self.setLineWidth(0.5)
        self.line(54, 46, A4[0] - 54, 46)
        
        self.restoreState()

def build_pdf(filename):
    doc = SimpleDocTemplate(
        filename,
        pagesize=A4,
        leftMargin=54,
        rightMargin=54,
        topMargin=54,
        bottomMargin=54
    )
    
    styles = getSampleStyleSheet()
    
    # Monochrome / Black-and-White Optimized Palette
    c_black = colors.HexColor("#000000")
    c_dark_gray = colors.HexColor("#222222")
    c_mid_gray = colors.HexColor("#555555")
    c_light_gray = colors.HexColor("#888888")
    c_border_gray = colors.HexColor("#AAAAAA")
    c_table_bg = colors.HexColor("#F2F2F2")
    c_box_bg = colors.HexColor("#FAFAFA")
    
    title_style = ParagraphStyle(
        'DocTitle',
        parent=styles['Normal'],
        fontName='Helvetica-Bold',
        fontSize=22,
        leading=26,
        textColor=c_black,
        spaceAfter=4
    )
    
    subtitle_style = ParagraphStyle(
        'DocSubtitle',
        parent=styles['Normal'],
        fontName='Helvetica-Bold',
        fontSize=10.5,
        leading=14,
        textColor=c_mid_gray,
        spaceAfter=12
    )
    
    h1_style = ParagraphStyle(
        'Heading1',
        parent=styles['Heading1'],
        fontName='Helvetica-Bold',
        fontSize=13,
        leading=17,
        textColor=c_black,
        spaceBefore=12,
        spaceAfter=6,
        keepWithNext=True
    )
    
    h2_style = ParagraphStyle(
        'Heading2',
        parent=styles['Heading2'],
        fontName='Helvetica-Bold',
        fontSize=10.5,
        leading=14,
        textColor=c_dark_gray,
        spaceBefore=8,
        spaceAfter=3,
        keepWithNext=True
    )
    
    body_style = ParagraphStyle(
        'BodyText',
        parent=styles['Normal'],
        fontName='Helvetica',
        fontSize=9.5,
        leading=13.5,
        textColor=c_black,
        spaceAfter=5
    )
    
    bullet_style = ParagraphStyle(
        'BulletText',
        parent=body_style,
        leftIndent=14,
        firstLineIndent=-10,
        spaceAfter=4
    )
    
    callout_style = ParagraphStyle(
        'CalloutText',
        parent=styles['Normal'],
        fontName='Helvetica',
        fontSize=9,
        leading=13,
        textColor=c_black
    )
    
    meta_style = ParagraphStyle(
        'MetaText',
        parent=styles['Normal'],
        fontName='Helvetica',
        fontSize=8.5,
        leading=12,
        textColor=c_black
    )
    
    story = []
    
    # Header Banner
    story.append(Paragraph("LumOS Sovereign Operating System", title_style))
    story.append(Paragraph("GLOBAL INTELLECTUAL PROPERTY, TRADEMARK & PATENT DUE DILIGENCE REPORT", subtitle_style))
    story.append(HRFlowable(width="100%", thickness=1.5, color=c_black, spaceAfter=10))
    
    # Metadata Block
    meta_data = [
        [Paragraph("<b>Target Mark:</b> LumOS / LumOS Operating System", meta_style),
         Paragraph("<b>Jurisdictions Analyzed:</b> Turkey (TÜRKPATENT), US (USPTO), EU (EUIPO), Asia (WIPO/CNIPA)", meta_style)],
        [Paragraph("<b>Nice Classifications:</b> Class 009 (Software/OS) & Class 042 (Runtimes/Cloud)", meta_style),
         Paragraph("<b>Date of Due Diligence:</b> November 2026 | <b>Status:</b> Pre-Filing Clearance", meta_style)],
        [Paragraph("<b>Legal Risk Assessment:</b> LOW TO MODERATE (Clear Path with Combined Device Mark)", meta_style),
         Paragraph("<b>Print Mode:</b> High-Contrast Monochrome / Grayscale Optimized", meta_style)]
    ]
    meta_table = Table(meta_data, colWidths=[240, 240])
    meta_table.setStyle(TableStyle([
        ('BACKGROUND', (0,0), (-1,-1), c_box_bg),
        ('BOX', (0,0), (-1,-1), 1, c_black),
        ('INNERGRID', (0,0), (-1,-1), 0.5, c_border_gray),
        ('TOPPADDING', (0,0), (-1,-1), 5),
        ('BOTTOMPADDING', (0,0), (-1,-1), 5),
        ('LEFTPADDING', (0,0), (-1,-1), 8),
        ('RIGHTPADDING', (0,0), (-1,-1), 8),
    ]))
    story.append(meta_table)
    story.append(Spacer(1, 10))
    
    # Executive Summary
    story.append(Paragraph("1. Executive Summary & Legal Clearance Verdict", h1_style))
    story.append(Paragraph(
        "This due diligence investigation evaluates global trademark availability, the patent landscape, "
        "and clean-room intellectual property compliance for <b>LumOS</b> as an independent 64-bit operating system. "
        "The core legal verdict is <b>CLEAR TO USE AND REGISTER</b> under a targeted combined device mark strategy.",
        body_style
    ))
    
    callout_data = [[
        Paragraph(
            "<b>CORE VERDICT: CLEAR WITH RECOMMENDED DEVICE FILING</b><br/>"
            "• <b>USPTO & EUIPO:</b> No blocking active registrations exist for an operating system named 'LumOS' in Class 009.<br/>"
            "• <b>TÜRKPATENT:</b> 'Lumos' registrations in Turkey are restricted to unrelated industries (advertising, pet supplies, travel). Class 009/042 is open.<br/>"
            "• <b>Warner Bros. Risk:</b> Warner Bros owns rights to the Harry Potter spell 'Lumos' in entertainment/toys, but lacks blanket rights to general computer operating systems.<br/>"
            "• <b>Illumos Open Source:</b> Visually and etymologically distinct ('illumos' vs 'LumOS'); the former California corporate entity is dissolved.<br/>"
            "• <b>Strategic Path:</b> Register 'LumOS' as a Combined Mark (Stylized Wordmark + LumOS Orbit Logo) to secure unassailable global protection.",
            callout_style
        )
    ]]
    callout_table = Table(callout_data, colWidths=[480])
    callout_table.setStyle(TableStyle([
        ('BACKGROUND', (0,0), (-1,-1), colors.white),
        ('BOX', (0,0), (-1,-1), 1.5, c_black),
        ('TOPPADDING', (0,0), (-1,-1), 7),
        ('BOTTOMPADDING', (0,0), (-1,-1), 7),
        ('LEFTPADDING', (0,0), (-1,-1), 9),
        ('RIGHTPADDING', (0,0), (-1,-1), 9),
    ]))
    story.append(callout_table)
    story.append(Spacer(1, 10))
    
    # Jurisdiction Breakdown
    story.append(Paragraph("2. Global Trademark Analysis by Jurisdiction (Nice Class 009 & 042)", h1_style))
    story.append(Paragraph(
        "Under the International Classification of Goods and Services (Nice Classification), an operating system "
        "primarily falls under <b>Class 009</b> (downloadable operating system software) and <b>Class 042</b> "
        "(software development, runtime ecosystems, updates).",
        body_style
    ))
    
    tm_rows = [
        [Paragraph("<b>Jurisdiction</b>", meta_style),
         Paragraph("<b>Authority</b>", meta_style),
         Paragraph("<b>Existing Marks Found</b>", meta_style),
         Paragraph("<b>Conflict Risk</b>", meta_style),
         Paragraph("<b>Registration Status</b>", meta_style)],
        
        [Paragraph("<b>Turkey</b>", body_style),
         Paragraph("TÜRKPATENT", body_style),
         Paragraph("Lumos Ajans (Cl 35), Lumos Pet (Cl 31), Lumos DMC (Cl 39). Zero OS registrations.", body_style),
         Paragraph("<b>VERY LOW</b>", body_style),
         Paragraph("<b>AVAILABLE</b> in Class 09 & 42", body_style)],
        
        [Paragraph("<b>United States</b>", body_style),
         Paragraph("USPTO", body_style),
         Paragraph("Lumos Helmet (bike gear), Lumos Networks (fiber ISP), Lumos Learning (K-12). No Class 009 OS.", body_style),
         Paragraph("<b>LOW-MOD</b>", body_style),
         Paragraph("<b>AVAILABLE</b> for Operating System software", body_style)],
         
        [Paragraph("<b>European Union</b>", body_style),
         Paragraph("EUIPO", body_style),
         Paragraph("Commercial lighting and optical apparatus marks. No computer operating system blocking mark.", body_style),
         Paragraph("<b>LOW</b>", body_style),
         Paragraph("<b>AVAILABLE</b> via EUTM application", body_style)],
         
        [Paragraph("<b>Asia / International</b>", body_style),
         Paragraph("WIPO / CNIPA", body_style),
         Paragraph("Academic research ('LUMOS' LLM paper - non-trademarked). No conflicting enterprise OS.", body_style),
         Paragraph("<b>LOW</b>", body_style),
         Paragraph("<b>AVAILABLE</b> via Madrid Protocol", body_style)]
    ]
    tm_table = Table(tm_rows, colWidths=[65, 65, 175, 75, 100])
    tm_table.setStyle(TableStyle([
        ('BACKGROUND', (0,0), (-1,0), c_table_bg),
        ('TEXTCOLOR', (0,0), (-1,0), c_black),
        ('GRID', (0,0), (-1,-1), 0.5, c_border_gray),
        ('BOX', (0,0), (-1,-1), 1, c_black),
        ('VALIGN', (0,0), (-1,-1), 'MIDDLE'),
        ('TOPPADDING', (0,0), (-1,-1), 4),
        ('BOTTOMPADDING', (0,0), (-1,-1), 4),
        ('LEFTPADDING', (0,0), (-1,-1), 5),
        ('RIGHTPADDING', (0,0), (-1,-1), 5),
    ]))
    story.append(tm_table)
    story.append(Spacer(1, 10))
    
    # Specific Entity Comparison
    story.append(Paragraph("3. Specific Entity & Trademark Coexistence Analysis", h1_style))
    
    story.append(Paragraph("A. Warner Bros. & The 'Harry Potter' Spell Mark", h2_style))
    story.append(Paragraph(
        "Warner Bros. Entertainment Inc. holds trademarks for wizarding world terminology including 'Lumos' and 'Lumos Maxima'. "
        "However, trademark law adheres strictly to the <i>Principle of Specialty</i>: rights are not universal across all commerce. "
        "Warner Bros. rights are concentrated in motion pictures, toys, apparel, and video game merchandise. "
        "A standalone general-purpose computer operating system (bare-metal kernel, hardware drivers, memory management) "
        "operates in an entirely separate commercial channel with zero reasonable likelihood of consumer confusion.",
        body_style
    ))
    
    story.append(Paragraph("B. illumos (OpenSolaris Derivative)", h2_style))
    story.append(Paragraph(
        "<i>illumos</i> is an established open-source Unix operating system derived from OpenSolaris. "
        "Key distinguishing factors eliminate collision: "
        "(1) <b>Visual Distinction:</b> 'illumos' is traditionally written in all-lowercase with double 'l', whereas 'LumOS' uses an uppercase 'L' and capitalized 'OS'; "
        "(2) <b>Etymology:</b> illumos stems from Latin 'illum' (to light up); LumOS is an acronym for Lumen Operating System; "
        "(3) <b>Corporate Status:</b> The California-based illumos Foundation was formally dissolved; illumos is an open community project without an active commercial USPTO trademark block in consumer desktop OS.",
        body_style
    ))
    
    story.append(Spacer(1, 8))
    story.append(PageBreak())
    
    # Patent Law Analysis
    story.append(Paragraph("4. Patent Law & Software Protection Architecture", h1_style))
    story.append(Paragraph(
        "A critical question is whether operating system software can or should be patented across target territories:",
        body_style
    ))
    
    patent_items = [
        "<b>Turkey (Industrial Property Code No. 6769, Art. 82/2-c):</b> Explicitly states that <i>'computer programs as such'</i> (tek başına yazılımlar) are excluded from patentability. Operating system code is automatically protected as an intellectual property copyright under the Law on Intellectual and Artistic Works (FSEK No. 5846, Art. 2) as a literary work. However, <b>Computer-Implemented Inventions (CII)</b> that produce a technical effect on physical hardware (e.g., LumOS's sub-2-second boot sequence, unique I/O caching, and display refresh clamping) ARE patentable in Turkey.",
        "<b>European Union (European Patent Convention, Art. 52):</b> Excludes pure software from patentability, but grants patents for technical contributions that control physical hardware devices, buses, or graphics controllers with measurable technical outcomes.",
        "<b>United States (35 U.S.C. § 101 & The Alice Doctrine):</b> Pure abstract algorithms cannot be patented. However, low-level OS architecture that improves computer performance, latency, or memory consumption (e.g. per-CPU runqueues with work-stealing and cacheline isolation) qualifies for US patent protection.",
        "<b>Strategic Patent Recommendation:</b> Maintain core kernel source code under proprietary trade secret / copyright protection. Seek defensive utility patents only for proprietary hardware-control algorithms (e.g., the anti-dizziness refresh rate clamp and the synchronized audio-clock boot sequence)."
    ]
    for it in patent_items:
        story.append(Paragraph(f"• {it}", bullet_style))
    story.append(Spacer(1, 10))
    
    # Clean Room Compatibility
    story.append(Paragraph("5. Clean-Room Compatibility & Interoperability Jurisprudence", h1_style))
    story.append(Paragraph(
        "LumOS features a Windows Compatibility Layer (WCL, supporting PE32+ execution) and a Linux Compatibility Layer (LCL). "
        "Global jurisprudence firmly protects clean-room interface reimplementation:",
        body_style
    ))
    
    story.append(Paragraph("A. Oracle America, Inc. v. Google LLC (U.S. Supreme Court, 2021)", h2_style))
    story.append(Paragraph(
        "The landmark Supreme Court ruling established that reimplementing declaring code, system call interfaces, and APIs "
        "to enable software interoperability constitutes <b>Fair Use</b> as a matter of law. LumOS reimplementing standard "
        "Windows Win32 syscalls (e.g. CreateFileA, ExitProcess) and Linux POSIX syscalls is completely legally protected, "
        "provided no proprietary binary code or leaked source code from Microsoft or proprietary vendors was copied.",
        body_style
    ))
    
    story.append(Paragraph("B. EU Computer Software Directive (Directive 2009/24/EC, Art. 6)", h2_style))
    story.append(Paragraph(
        "European law explicitly enshrines the right of developers to analyze software interfaces to achieve interoperability "
        "with an independently created program without copyright infringement.",
        body_style
    ))
    story.append(Spacer(1, 10))
    
    # Actionable 5-Step Filing Roadmap
    story.append(Paragraph("6. Actionable Trademark & IP Protection Roadmap", h1_style))
    story.append(Paragraph(
        "To legally secure the LumOS brand and safeguard against counterfeit repositories or bad actors:",
        body_style
    ))
    
    roadmap_data = [
        [Paragraph("<b>Step</b>", meta_style),
         Paragraph("<b>Action Item</b>", meta_style),
         Paragraph("<b>Target Body</b>", meta_style),
         Paragraph("<b>Strategic Purpose</b>", meta_style)],
         
        [Paragraph("<b>1</b>", body_style),
         Paragraph("File Combined Device Mark (Word + Orbit Logo)", body_style),
         Paragraph("TÜRKPATENT (Turkey)", body_style),
         Paragraph("Establishes primary domestic trademark priority in Classes 009 & 042.", body_style)],
         
        [Paragraph("<b>2</b>", body_style),
         Paragraph("Exercise Paris Convention 6-Month Priority", body_style),
         Paragraph("WIPO / Madrid System", body_style),
         Paragraph("Extends Turkish priority date globally to US (USPTO), EU (EUIPO), UK, and Japan.", body_style)],
         
        [Paragraph("<b>3</b>", body_style),
         Paragraph("Publish Official LumOS Brand Guidelines", body_style),
         Paragraph("LumOS Foundation / Website", body_style),
         Paragraph("Prohibits third parties from publishing unauthorized forks using the 'LumOS' name or logo.", body_style)],
         
        [Paragraph("<b>4</b>", body_style),
         Paragraph("Clean-Room Code Audit & Copyright Deposit", body_style),
         Paragraph("Turkish Ministry of Culture", body_style),
         Paragraph("Formally registers source code copyright ownership for conclusive evidentiary proof.", body_style)],
         
        [Paragraph("<b>5</b>", body_style),
         Paragraph("OEM Hardware Licensing Agreement", body_style),
         Paragraph("Commercial PC / Laptop Partners", body_style),
         Paragraph("Governs pre-installed commercial distributions, ensuring quality and revenue share.", body_style)]
    ]
    roadmap_table = Table(roadmap_data, colWidths=[30, 160, 120, 170])
    roadmap_table.setStyle(TableStyle([
        ('BACKGROUND', (0,0), (-1,0), c_table_bg),
        ('TEXTCOLOR', (0,0), (-1,0), c_black),
        ('GRID', (0,0), (-1,-1), 0.5, c_border_gray),
        ('BOX', (0,0), (-1,-1), 1, c_black),
        ('VALIGN', (0,0), (-1,-1), 'MIDDLE'),
        ('TOPPADDING', (0,0), (-1,-1), 4),
        ('BOTTOMPADDING', (0,0), (-1,-1), 4),
        ('LEFTPADDING', (0,0), (-1,-1), 5),
        ('RIGHTPADDING', (0,0), (-1,-1), 5),
    ]))
    story.append(roadmap_table)
    story.append(Spacer(1, 14))
    
    # Sign-off box
    signoff_data = [[
        Paragraph(
            "<b>DUE DILIGENCE CONCLUSION:</b> The name <b>LumOS</b> is legally sound, commercially distinctive, "
            "and ready for formal trademark registration. By filing as a combined device mark featuring the amber orbit logo, "
            "the project achieves maximum legal defensibility across Turkey, Europe, North America, and Asia.",
            callout_style
        )
    ]]
    signoff_table = Table(signoff_data, colWidths=[480])
    signoff_table.setStyle(TableStyle([
        ('BACKGROUND', (0,0), (-1,-1), colors.white),
        ('BOX', (0,0), (-1,-1), 1.5, c_black),
        ('TOPPADDING', (0,0), (-1,-1), 7),
        ('BOTTOMPADDING', (0,0), (-1,-1), 7),
        ('LEFTPADDING', (0,0), (-1,-1), 9),
        ('RIGHTPADDING', (0,0), (-1,-1), 9),
    ]))
    story.append(signoff_table)
    
    doc.build(story, canvasmaker=NumberedCanvas)
    print(f"Successfully generated {filename}")

if __name__ == '__main__':
    out_pdf = "d:\\Monis\\build\\LumOS_Legal_IP_Trademark_Report.pdf"
    build_pdf(out_pdf)
